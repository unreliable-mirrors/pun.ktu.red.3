// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp> // issue #111: midi_pressure_parameter, midi_pitch_parameter

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace pun::engine {

namespace {

// The engine's track count (issue #29): at least one (an instrument to
// play), at most what a voice and a playhead event can name.
std::size_t track_count_of(const EngineConfig& config) noexcept
{
    return std::clamp<std::size_t>(config.tracks, 1, VoicePositionEvent::track_mask + 1u);
}

} // namespace

Engine::Instrument::Instrument(std::size_t t, std::size_t capacity, std::size_t retire_capacity)
    : track(t), exchange(retire_capacity), held_capacity(capacity)
{
    held = std::make_unique<const ProjectSnapshot*[]>(held_capacity);
    for (auto& h : held_sets) {
        h = std::make_unique<const PitchSet*[]>(held_capacity);
    }
}

Engine::Instrument::~Instrument()
{
    for (std::size_t i = 0; i < held_count; ++i) {
        delete held[i];
    }
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t i = 0; i < held_sets_count[c]; ++i) {
            delete held_sets[c][i];
        }
    }
}

Engine::Engine(const EngineConfig& config)
    : guard_(config.violation_handler, config.violation_context),
      clock_(config.clock != nullptr ? config.clock : &internal_clock_),
      commands_(config.command_capacity),
      events_(config.event_capacity),
      schedule_(std::make_unique<Scheduled[]>(std::max<std::size_t>(config.schedule_capacity, 1))),
      schedule_capacity_(std::max<std::size_t>(config.schedule_capacity, 1)),
      track_count_(track_count_of(config)),
      listen_seconds_(config.listen_seconds > 0.0 ? config.listen_seconds : 30.0),
      listen_exchange_(config.snapshot_retire_capacity),
      tracks_(track_count_),
      take_margin_seconds_(config.take_copy_margin_seconds >= 0.0 ? config.take_copy_margin_seconds : 0.0),
      take_silence_(config.take_silence_threshold),
      take_copier_background_(config.take_copier_background),
      take_arms_(track_count_),
      take_marks_(std::max<std::size_t>(config.take_mark_capacity, 1)),
      pending_takes_(),
      last_takes_(track_count_),
      pool_(config.voices, config.steal_fade_slots, config.live_shifters, config.pitch_shifter, track_count_),
      hear_pool_(config.hear_voices, config.hear_fade_slots, config.hear_live_shifters, config.pitch_shifter, 1),
      clip_store_(config.snapshot_retire_capacity),
      scene_store_(config.snapshot_retire_capacity),
      players_(track_count_),
      track_words_(track_count_),
      key_events_(64)
{
    voice_position_hz_ = config.voice_position_hz;
    played_notes_bars_ = config.played_notes_bars;
    channels_ = std::make_unique<TrackChannel[]>(track_count_); // issue #41
    varis_ = std::make_unique<TrackVari[]>(track_count_);       // issue #296
    bus_chunk_.assign(track_count_ * 2, nullptr);
    bus_used_.assign(track_count_, 0);
    channel_smoothing_ms_ = config.channel_smoothing_ms >= 0.0 ? config.channel_smoothing_ms : 0.0;
    meter_hz_ = config.meter_hz;
    fx_fade_ms_ = config.fx_fade_ms >= 0.0 ? config.fx_fade_ms : 0.0; // issue #42
    fx_.reserve(track_count_);
    for (std::size_t t = 0; t < track_count_; ++t) {
        fx_.push_back(std::make_unique<FxChain>(config.snapshot_retire_capacity, t)); // seeded by track (#192)
    }
    midi_fx_.reserve(track_count_); // issue #54
    midi_sinks_.resize(track_count_);
    for (std::size_t t = 0; t < track_count_; ++t) {
        midi_fx_.push_back(std::make_unique<MidiFxChain>(config.snapshot_retire_capacity));
        midi_sinks_[t].engine = this;
        midi_sinks_[t].track = static_cast<std::uint32_t>(t);
    }
    comps_ = std::make_unique<TrackCompressor[]>(track_count_); // issue #47
    mod_.init(track_count_); // issue #108
    cue_on_ = std::make_unique<std::atomic<bool>[]>(track_count_); // issue #52
    cue_routes_ = std::make_unique<CueRoute[]>(track_count_);
    for (std::size_t t = 0; t < track_count_; ++t) {
        cue_on_[t].store(false, std::memory_order_relaxed);
    }
    track_clips_ = std::make_unique<SharedTrackClip[]>(track_count_); // issue #35
    rec_arms_.assign(track_count_, RecArm{}); // issue #36
    shared_recs_ = std::make_unique<SharedRec[]>(track_count_);
    rec_controls_.resize(track_count_);
    repoint_controls_.resize(track_count_); // issue #39
    played_.reserve(track_count_);
    for (std::size_t t = 0; t < track_count_; ++t) {
        played_.push_back(std::make_unique<PlayedNotesBuffer>(std::max<std::size_t>(config.played_notes_capacity, 2)));
    }
    // Shared background threads (issue #29): a few for every track, not a
    // thread per sound per track.
    pitch_workers_ = std::make_unique<WorkerPool>(config.pitch_workers, config.pitch_cache.idle_poll);
    keymap_budget_ = std::make_shared<KeymapBudget>(config.keymap_cache_bytes); // issue #196, #251
    sound_workers_ = std::make_unique<WorkerPool>(config.sound_workers, std::chrono::milliseconds{50});
    stretch_workers_ = std::make_unique<WorkerPool>(std::max<std::size_t>(1, config.stretch_workers),
                                                    std::chrono::milliseconds{50});
    // One snapshot pinned per voice slot at most, per track, plus room for a
    // couple that wait on a full retire queue.
    const std::size_t held_capacity = pool_.voice_count() + pool_.fade_slot_count() + hear_pool_.voice_count() +
                                      hear_pool_.fade_slot_count() + 2; // HEAR's too (issue #327)
    tempo_copies_max_ = config.tempo_copies; // issue #339
    tempo_copy_bytes_ = config.tempo_copy_bytes;
    stretch_settings_ = config.stretch;
    instruments_.reserve(track_count_);
    for (std::size_t t = 0; t < track_count_; ++t) {
        auto in = std::make_unique<Instrument>(t, held_capacity, config.snapshot_retire_capacity);
        Instrument* p = in.get();
        for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
            in->caches[index(sound)] = std::make_unique<PitchCache>(config.pitch_cache, pitch_workers_.get());
            in->analyzers[index(sound)] = std::make_unique<KeyAnalyzer>(
                [this, p, sound](const KeyAnalyzer::Job& job, const PitchDetection& result) {
                    key_analysed(*p, sound, job, result);
                },
                config.key_analyzer, sound_workers_.get());
            in->shapers[index(sound)] = std::make_unique<SoundShaper>(
                pool_.sinc_table(),
                [this, p, sound](const SoundShaper::Job& job, std::shared_ptr<const Sample> rendered) {
                    shape_rendered(*p, sound, job, std::move(rendered));
                },
                config.sound_shaper, sound_workers_.get());
            in->stretchers[index(sound)] = std::make_unique<SoundStretcher>(
                [this, p, sound](const SoundStretcher::Job& job, std::shared_ptr<const Sample> rendered) {
                    stretch_rendered(*p, sound, job, std::move(rendered));
                },
                config.sound_shaper, stretch_workers_.get(), config.stretch);
        }
        instruments_.push_back(std::move(in));
    }
    if (config.sound_shaper.background) { // issue #339: after the stretchers of what plays
        stretch_workers_->add([this] { return render_tempo_copy_next(); });
        sound_workers_->add([this] { return analyse_world_next(); }); // issue #420
    }
    housekeeping_ = std::make_unique<HousekeepingThread>(
        [this] {
            listen_exchange_.collect(); // replaced ListenSets, and buffers no one holds
            clip_store_.collect();      // replaced ClipSets, and clip versions no one holds (issue #32)
            scene_store_.collect();     // replaced SceneSets, and scene versions no one holds (issue #58)
            chain_store_.collect();     // replaced Chain versions (issue #144)
            (void)mod_scene_exchange_.collect(); // replaced SCENE modulator tables (issue #258)
            (void)preview_exchange_.collect(); // replaced preview audio (issue #449)
            for (const auto& fx : fx_) {
                (void)fx->collect();    // replaced FX chains, and effects no one holds (issue #42)
            }
            for (const auto& m : midi_fx_) {
                (void)m->collect();     // replaced MIDI FX chains (issue #54)
            }
            for (const auto& in : instruments_) {
                in->exchange.collect();
                in->caches[0]->collect();
                in->caches[1]->collect();
            }
            if (!root_by_caller_.load(std::memory_order_acquire)) {
                (void)apply_pending_root(); // a note taken by SET ROOT (issue #455: else the caller's)
            }
            if (!export_.load(std::memory_order_relaxed)) { // an export plays its copies made ahead (issue #339)
                (void)follow_tempo();   // KEEP PITCH follows a new tempo (issue #188)
            }
            if (take_copier_background_) {
                (void)copy_takes(); // marked takes whose range is written
            }
        },
        config.housekeeping_period);
    pitch_workers_->start();
    sound_workers_->start();
    stretch_workers_->start();
}

Engine::~Engine()
{
    {
        // Under the lock (issue #173): a housekeeping tick that passed its check
        // of closing_ before this either finished, or sees it once it has the
        // lock, before the shapers, stretchers and analysers below are reset.
        std::lock_guard lock(shape_mutex_);
        closing_.store(true); // no more roots applied from the analysers or housekeeping
    }
    for (const auto& in : instruments_) {
        in->caches[0]->stop(); // a render in progress ends within a chunk
        in->caches[1]->stop();
    }
    for (const auto& in : instruments_) {
        for (const SoundState& s : in->sounds) { // issue #339 (closing_: nothing changes them now)
            for (const TempoCopyState& c : s.copies) {
                if (c.keys != nullptr) {
                    c.keys->stop();
                }
            }
        }
        in->stretchers[0]->cancel(); // a stretch in progress stops within a chunk
        in->stretchers[1]->cancel();
    }
    sound_workers_->stop(); // no more publishes from the shapers' and analysers' steps
    stretch_workers_->stop();
    pitch_workers_->stop();
    for (const auto& in : instruments_) {
        for (auto& s : in->shapers) {
            s.reset();
        }
        for (auto& s : in->stretchers) {
            s.reset();
        }
        for (auto& a : in->analyzers) {
            a.reset();
        }
    }
    housekeeping_.reset(); // stop and run the last collect() before the exchanges go
    instruments_.clear();  // frees the held snapshots and sets
    for (std::size_t i = 0; i < preview_held_count_; ++i) { // issue #449: replaced, not retired yet
        delete preview_held_[i];
    }
    preview_held_count_ = 0;
}

void Engine::prepare(double sample_rate, std::uint32_t max_block_size)
{
    if (!(sample_rate > 0.0) || max_block_size == 0) {
        throw std::invalid_argument("Engine::prepare: sample rate and maximum block size must be positive");
    }
    const double grid_before = grid_beat_position(); // where a REC pass ends (issue #36)
    mix_left_.assign(max_block_size, 0.0f);
    mix_right_.assign(max_block_size, 0.0f);
    // Track buses (issue #41): one stereo block per track.
    buses_.assign(track_count_ * 2 * static_cast<std::size_t>(max_block_size), 0.0f);
    std::fill(bus_used_.begin(), bus_used_.end(), std::uint8_t{0});
    const auto ramp = static_cast<std::uint32_t>(std::llround(channel_smoothing_ms_ * sample_rate / 1000.0));
    const bool any_solo = solo_count_.load(std::memory_order_relaxed) != 0;
    for (std::size_t t = 0; t < track_count_; ++t) {
        channels_[t].set_solo_cut(any_solo && !channels_[t].soloed()); // issue #176: every track starts on MAIN
        channels_[t].prepare(ramp);
    }
    // TRACK FX (issue #42): every effect prepared for the rate; the chains
    // start the next block settled.
    fx_scratch_.prepare(max_block_size);
    fx_beats_.assign(max_block_size / 256 + 4, BeatSegment{}); // issue #337: more beats than a block can have
    // COMP's KEY (issue #256, ADR 0300): a key buffer per keyable track and
    // a silent block, made here so turning a KEY on allocates nothing.
    {
        const std::size_t keyable = std::min<std::size_t>(track_count_, CompEffect::max_key_track);
        key_buffers_.assign(keyable * 2 * static_cast<std::size_t>(max_block_size), 0.0f);
        key_silence_.assign(max_block_size, 0.0f);
        key_lefts_.assign(keyable, key_silence_.data());
        key_rights_.assign(keyable, key_silence_.data());
        key_filled_.assign(keyable, 0);
        fx_key_sources_.assign(track_count_, 0);
        fx_order_.resize(track_count_);
        for (std::size_t t = 0; t < track_count_; ++t) {
            fx_order_[t] = static_cast<std::uint8_t>(t);
        }
        key_wanted_ = 0;
        key_written_ = 0;
        fx_keys_ = FxKeys{key_lefts_.data(), key_rights_.data(), keyable, key_silence_.data(), 0, 0};
    }
    const auto fx_fade = static_cast<std::uint32_t>(std::llround(fx_fade_ms_ * sample_rate / 1000.0));
    for (const auto& fx : fx_) {
        fx->prepare(sample_rate, max_block_size, fx_fade);
    }
    // MIDI FX (issue #54): prepared, nothing held (the voices are reset);
    // each chain is rebuilt at the next block.
    for (const auto& m : midi_fx_) {
        m->prepare(sample_rate);
    }
    midi_fx_running_ = 0;
    midi_fx_following_ = 0;
    for (std::size_t t = 0; t < track_count_; ++t) { // issue #47: the channel's smoothing time
        comps_[t].prepare(sample_rate, std::max<std::uint32_t>(ramp, 1));
    }
    // MASTER (issue #51): settled in the current settings.
    master_comp_.prepare(sample_rate, std::max<std::uint32_t>(ramp, 1));
    limiter_.prepare(sample_rate);
    // The master level (ADR 0376): its cut on the fader, its boost before
    // the LIMIT, both settled; the boost ramps in the fader's time.
    master_ramp_ = std::max<std::uint32_t>(ramp, 1);
    master_fader_.prepare(master_ramp_, std::min(master_fader_.level_db(), 0.0f), master_fader_.pan());
    master_boost_.jump(level_gain(std::max(master_fader_.level_db(), 0.0f)));
    clip_post_ = false;
    // CUE (issue #52): its block buffers and the delay that lines it up
    // with MAIN (the longest limiter latency, plus a block). Every track
    // starts on MAIN, as with no pair; a cued one jumps to CUE in the first
    // block that has the pair (issue #73: never heard on MAIN).
    cue_left_.assign(max_block_size, 0.0f);
    cue_right_.assign(max_block_size, 0.0f);
    cue_line_frames_ =
        limit_latency_frames(limit_param_info(LimitParam::lookahead).max, true, sample_rate) + max_block_size;
    cue_line_.assign(2 * static_cast<std::size_t>(cue_line_frames_), 0.0f);
    cue_line_w_ = 0;
    cue_line_latency_ = limiter_.latency();
    cue_mix_seen_ = cue_mix();
    cue_used_ = false;
    cue_now_ = false;
    cue_fader_.prepare(std::max<std::uint32_t>(ramp, 1));
    for (std::size_t t = 0; t < track_count_; ++t) {
        cue_routes_[t].prepare(ramp, false);
    }
    // PANIC HOLD (issue #53): no fade in progress.
    hush_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(panic_fade_ms * 0.001 * sample_rate)));
    panic_release_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(panic_release_ms * 0.001 * sample_rate)));
    hush_ = Hush::none;
    hold_asked_ = false;
    hush_gain_.jump(1.0f);
    panic_holding_.store(false, std::memory_order_relaxed);
    for (TrackWords& w : track_words_) { // issue #350
        w = TrackWords{};
    }
    chord_frames_ = std::llround(live_chord_seconds * sample_rate);
    meter_interval_ = meter_hz_ > 0.0 ? std::max<std::int64_t>(1, std::llround(sample_rate / meter_hz_)) : 0;
    meter_next_ = meter_interval_;
    clock_->prepare(sample_rate);
    if (clock_ != &internal_clock_) {
        internal_clock_.prepare(sample_rate);
    }
    pool_.prepare(sample_rate); // held snapshots are no longer used: retired at the next block
    tempo_bpm_.store(clock_->state().tempo_bpm, std::memory_order_relaxed);
    store_meter();
    transport_beat_position_.store(clock_->state().beat_position, std::memory_order_relaxed);
    grid_beat_position_.store(clock_->grid().beat_position, std::memory_order_relaxed);
    posted_voice_count_ = 0;
    voice_position_interval_ =
        voice_position_hz_ > 0.0 ? std::max<std::int64_t>(1, std::llround(sample_rate / voice_position_hz_)) : 0;
    next_voice_positions_ = 0;
    posted_positions_ = 0;
    keys_not_cached_ = 0;
    take_arms_.assign(take_arms_.size(), TakeArm{}); // a REC take running is dropped: its buffer goes
    armed_count_ = 0;
    take_recording_ = 0;
    for (std::size_t t = 0; t < rec_arms_.size(); ++t) { // issue #36: a pass ends here (not on the audio thread)
        if (rec_arms_[t].phase != RecPhase::idle) {
            const bool started = rec_arms_[t].phase != RecPhase::armed;
            rec_arms_[t].phase = RecPhase::idle;
            publish_rec_ended(t, started ? grid_before : rec_arms_[t].start_beat, started);
        }
    }
    rec_counting_ = 0;
    rec_active_ = 0;
    bar_line_count_ = 0;
    take_limit_frames_ = static_cast<std::int64_t>(std::max(1.0, std::round(listen_seconds_ * sample_rate)));
    swallowed_.fill(false);
    note_track_.fill(0);
    for (const auto& p : played_) {
        p->clear(); // sample times start over (issue #34)
    }
    // Repoints (issue #39) the schedule still holds, or waiting for their
    // clip: taken now (the copy is published before its repoint is sent),
    // so none is lost with the schedule below.
    for (std::size_t i = schedule_count_; i-- > 0;) {
        if (schedule_[i].command.type == CommandType::repoint_clip) {
            repoint_command(schedule_[i].command.payload.repoint_clip, sample_time_);
        } else if (schedule_[i].command.type == CommandType::print_clip) {
            print_command(schedule_[i].command.payload.print_clip, sample_time_); // issue #446: likewise
        } else if (schedule_[i].command.type == CommandType::analysis_tap) {
            analysis_tap_command(schedule_[i].command.payload.analysis_tap); // issue #223: likewise
        } else if (schedule_[i].command.type == CommandType::set_tempo) {
            tempos_taken_.fetch_add(1, std::memory_order_acq_rel); // dropped (issue #339)
        }
    }
    for (std::size_t t = 0; t < players_.size(); ++t) {
        try_repoint(t, true);
        land_print(t, true, sample_time_); // issue #446: a print waiting lands now
    }
    if (scene_playing_ != no_scene && !scene_pending_.active) { // the playing scene waits too (issue #59)
        scene_pending_.active = true;
        scene_pending_.resolved = true;
        scene_pending_.scene = scene_playing_;
        scene_pending_.quantize = LaunchQuantize::bar;
        scene_pending_.resumed = true; // issue #339
        scene_pending_.source = scene_run_.source;
    }
    scene_playing_ = no_scene;
    chain_ = ChainRun{}; // the SONG CHAIN stops (issue #145); its scene waits as above
    chain_now_ = nullptr;
    publish_chain_position(ChainPositionEvent{});
    for (ClipPlayer& p : players_) { // the voices are reset: every clip waits, and starts with the transport
        if (p.clip != no_clip && !p.pending) {
            p.pending = true;
            p.pending_phase = true;
            p.pending_clip = p.clip;
            p.pending_quantize = LaunchQuantize::bar;
            p.follows = scene_pending_.active && scene_pending_.resolved && p.scene != no_scene &&
                        p.scene == scene_pending_.scene;
            p.pending_cell = p.follows ? no_scene : p.scene; // a cell launch keeps its scene (issue #75)
        }
        p.clip = no_clip;
        p.started = false;
        p.sounding_count = 0;
        p.step = -1;
    }
    count_players();
    publish_scene_state();
    schedule_count_ = 0;
    sample_time_ = 0;
    sample_rate_ = sample_rate;
    max_block_size_ = max_block_size;
    // SPECTRUM (issue #223): every live tap goes on at this rate (its count
    // running on; the frames from before not read again).
    for (const LiveAnalysisTap& tap : analysis_live_) {
        if (tap.ring != nullptr) {
            tap.ring->restart(sample_rate);
        }
    }
    prepare_click(sample_rate); // issue #78: its sounds and block; no count-in
    prepare_audition(sample_rate); // issue #105: its block; no audition
    prepare_hear(sample_rate, ramp); // issue #327: its voices and block; nothing to hear
    prepare_preview(sample_rate); // issue #449: its block; nothing plays
    prepare_modulation(sample_rate, max_block_size); // issue #108: the bank as the control thread has it
    {
        // New buffers for every live track, at this rate: listening starts
        // over with engine sample time.
        std::lock_guard lock(tracks_mutex_);
        listen_rate_ = sample_rate;
        listen_block_ = max_block_size;
        for (TrackListen& t : tracks_) {
            t.buffer = make_listen_buffer_locked(t.source);
        }
        publish_tracks_locked();
    }
    prepared_ = true;
}

std::shared_ptr<ListenBuffer> Engine::make_listen_buffer_locked(const TrackSource& source) const
{
    if (!source.live() || !(listen_rate_ > 0.0)) {
        return nullptr;
    }
    const auto frames = static_cast<std::size_t>(std::max(1.0, std::round((listen_seconds_ + take_margin_seconds_) * listen_rate_)));
    return std::make_shared<ListenBuffer>(source.channels, frames, listen_block_, listen_rate_);
}

void Engine::publish_tracks_locked()
{
    auto set = std::make_unique<ListenSet>();
    set->tracks = tracks_;
    listen_exchange_.publish(std::move(set));
}

bool Engine::set_track_source(std::size_t track, TrackSource source)
{
    if (track >= track_count_ || !source.valid()) {
        return false;
    }
    if (!source.live()) {
        source = TrackSource::none();
    }
    std::shared_ptr<ListenBuffer> replaced; // released after the lock
    std::lock_guard lock(tracks_mutex_);
    TrackListen& t = tracks_[track];
    if (t.source == source) {
        return true;
    }
    t.source = source;
    replaced = std::exchange(t.buffer, make_listen_buffer_locked(source));
    publish_tracks_locked();
    return true;
}

bool Engine::set_track_monitor(std::size_t track, bool on)
{
    if (track >= track_count_) {
        return false;
    }
    std::lock_guard lock(tracks_mutex_);
    if (tracks_[track].monitor != on) {
        tracks_[track].monitor = on;
        publish_tracks_locked();
    }
    return true;
}

// The mixer and FX setters below bump the set revision when what they set
// differs from before (issue #137).

bool Engine::set_track_level(std::size_t track, float db) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const float before = channels_[track].level_db();
    if (!channels_[track].set_level_db(db)) {
        return false;
    }
    note_set_change(before, channels_[track].level_db(), set_change_channels);
    return true;
}

bool Engine::set_track_pan(std::size_t track, float pan) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const float before = channels_[track].pan();
    if (!channels_[track].set_pan(pan)) {
        return false;
    }
    note_set_change(before, channels_[track].pan(), set_change_channels);
    return true;
}

bool Engine::set_track_vari(std::size_t track, float vari) noexcept
{
    if (track >= track_count_ || vari != vari) {
        return false;
    }
    vari = std::clamp(vari, static_cast<float>(VoicePool::min_vari), static_cast<float>(VoicePool::max_vari));
    note_set_change(varis_[track].set.exchange(vari, std::memory_order_relaxed), vari, set_change_channels);
    return true;
}

float Engine::track_vari(std::size_t track) const noexcept
{
    return track < track_count_ ? varis_[track].set.load(std::memory_order_relaxed) : 1.0f;
}

float Engine::track_vari_now(std::size_t track) const noexcept
{
    return track < track_count_ ? varis_[track].now.load(std::memory_order_relaxed) : 1.0f;
}

bool Engine::set_track_mute(std::size_t track, bool on) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const bool before = channels_[track].muted();
    channels_[track].set_mute(on);
    note_set_change(before, on, set_change_channels);
    return true;
}

bool Engine::set_track_solo(std::size_t track, bool on) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const bool before = channels_[track].exchange_solo(on);
    if (before != on) {
        if (on) {
            solo_count_.fetch_add(1, std::memory_order_relaxed);
        } else {
            solo_count_.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    note_set_change(before, on, set_change_channels);
    return true;
}

bool Engine::track_solo(std::size_t track) const noexcept
{
    return track < track_count_ && channels_[track].soloed();
}

bool Engine::any_track_solo() const noexcept
{
    return solo_count_.load(std::memory_order_relaxed) != 0;
}

Engine::TrackChannelStatus Engine::track_channel(std::size_t track) const noexcept
{
    if (track >= track_count_) {
        return {};
    }
    const TrackChannel& c = channels_[track];
    return {c.level_db(), c.pan(), c.muted()};
}

bool Engine::set_track_cue(std::size_t track, bool on) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    cue_on_[track].store(on, std::memory_order_relaxed);
    return true;
}

bool Engine::track_cue(std::size_t track) const noexcept
{
    return track < track_count_ && cue_on_[track].load(std::memory_order_relaxed);
}

bool Engine::set_cue_mix(float main_share) noexcept
{
    if (main_share != main_share) {
        return false;
    }
    cue_mix_.store(std::clamp(main_share, 0.0f, 1.0f), std::memory_order_relaxed);
    return true;
}

template <typename Change>
bool Engine::change_track_fx(std::size_t track, Change&& change)
{
    if (track >= track_count_) {
        return false;
    }
    const SetFxChain before = fx_set(track);
    if (!change(*fx_[track])) {
        return false;
    }
    note_set_change(before, fx_set(track), set_change_channels);
    return true;
}

template <typename Change>
bool Engine::change_track_midi_fx(std::size_t track, Change&& change)
{
    if (track >= track_count_) {
        return false;
    }
    const SetMidiFxChain before = midi_fx_set(track);
    if (!change(*midi_fx_[track])) {
        return false;
    }
    note_set_change(before, midi_fx_set(track), set_change_channels);
    return true;
}

bool Engine::set_track_fx(std::size_t track, std::size_t slot, EffectType type)
{
    return change_track_fx(track, [&](FxChain& c) { return c.set(slot, type); });
}

bool Engine::remove_track_fx(std::size_t track, std::size_t slot)
{
    return change_track_fx(track, [&](FxChain& c) { return c.remove(slot); });
}

bool Engine::duplicate_track_fx(std::size_t track, std::size_t slot)
{
    return change_track_fx(track, [&](FxChain& c) { return c.duplicate(slot); });
}

bool Engine::move_track_fx(std::size_t track, std::size_t slot, int direction)
{
    return change_track_fx(track, [&](FxChain& c) { return c.move(slot, direction); });
}

bool Engine::set_track_fx_on(std::size_t track, std::size_t slot, bool on)
{
    return change_track_fx(track, [&](FxChain& c) { return c.set_on(slot, on); });
}

bool Engine::set_track_fx_mix(std::size_t track, std::size_t slot, float mix)
{
    return change_track_fx(track, [&](FxChain& c) { return c.set_mix(slot, mix); });
}

bool Engine::set_track_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value)
{
    return change_track_fx(track, [&](FxChain& c) { return c.set_param(slot, index, value); });
}

bool Engine::set_track_fx_rate_source(std::size_t track, std::size_t slot, std::size_t modulator)
{
    return change_track_fx(track, [&](FxChain& c) { return c.set_rate_source(slot, modulator); });
}

bool Engine::set_track_fx_bypass(std::size_t track, bool on)
{
    return change_track_fx(track, [&](FxChain& c) {
        c.set_bypass(on);
        return true;
    });
}

bool Engine::restart_track_fx(std::size_t track)
{
    if (track >= track_count_) {
        return false;
    }
    fx_[track]->restart();
    return true;
}

FxChainStatus Engine::track_fx(std::size_t track) const
{
    return track < track_count_ ? fx_[track]->status() : FxChainStatus{};
}

bool Engine::set_track_midi_fx(std::size_t track, std::size_t slot, MidiFxType type)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) { return c.set(slot, type); });
}

bool Engine::remove_track_midi_fx(std::size_t track, std::size_t slot)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) { return c.remove(slot); });
}

bool Engine::duplicate_track_midi_fx(std::size_t track, std::size_t slot)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) { return c.duplicate(slot); });
}

bool Engine::move_track_midi_fx(std::size_t track, std::size_t slot, int direction)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) { return c.move(slot, direction); });
}

bool Engine::set_track_midi_fx_on(std::size_t track, std::size_t slot, bool on)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) { return c.set_on(slot, on); });
}

bool Engine::set_track_midi_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) { return c.set_param(slot, index, value); });
}

bool Engine::set_track_midi_fx_bypass(std::size_t track, bool on)
{
    return change_track_midi_fx(track, [&](MidiFxChain& c) {
        c.set_bypass(on);
        return true;
    });
}

MidiFxChainStatus Engine::track_midi_fx(std::size_t track) const
{
    return track < track_count_ ? midi_fx_[track]->status() : MidiFxChainStatus{};
}

bool Engine::set_track_comp_on(std::size_t track, bool on) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const SetCompressor before = comp_set(comps_[track]);
    comps_[track].set_on(on);
    note_set_change(before, comp_set(comps_[track]), set_change_channels);
    return true;
}

bool Engine::set_track_comp_auto_makeup(std::size_t track, bool on) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const SetCompressor before = comp_set(comps_[track]);
    comps_[track].set_auto_makeup(on);
    note_set_change(before, comp_set(comps_[track]), set_change_channels);
    return true;
}

bool Engine::set_track_comp_param(std::size_t track, CompParam p, float value) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    const SetCompressor before = comp_set(comps_[track]);
    if (!comps_[track].set_param(p, value)) {
        return false;
    }
    note_set_change(before, comp_set(comps_[track]), set_change_channels);
    return true;
}

TrackCompressorStatus Engine::track_comp(std::size_t track) const noexcept
{
    return track < track_count_ ? comps_[track].status() : TrackCompressor{}.status();
}

void Engine::set_master_comp_on(bool on) noexcept
{
    const SetMaster before = master_set();
    master_comp_.set_on(on);
    note_set_change(before, master_set(), set_change_master);
}

void Engine::set_master_comp_auto_makeup(bool on) noexcept
{
    const SetMaster before = master_set();
    master_comp_.set_auto_makeup(on);
    note_set_change(before, master_set(), set_change_master);
}

bool Engine::set_master_comp_param(CompParam p, float value) noexcept
{
    const SetMaster before = master_set();
    if (!master_comp_.set_param(p, value)) {
        return false;
    }
    note_set_change(before, master_set(), set_change_master);
    return true;
}

void Engine::set_master_limit_on(bool on) noexcept
{
    const SetMaster before = master_set();
    limiter_.set_on(on);
    note_set_change(before, master_set(), set_change_master);
}

void Engine::set_master_limit_true_peak(bool on) noexcept
{
    const SetMaster before = master_set();
    limiter_.set_true_peak(on);
    note_set_change(before, master_set(), set_change_master);
}

bool Engine::set_master_limit_param(LimitParam p, float value) noexcept
{
    const SetMaster before = master_set();
    if (!limiter_.set_param(p, value)) {
        return false;
    }
    note_set_change(before, master_set(), set_change_master);
    return true;
}

bool Engine::set_master_level_db(float db) noexcept
{
    if (!(db == db)) {
        return false;
    }
    const float before = master_fader_.level_db();
    if (!master_fader_.set_level_db(std::min(db, master_level_max_db))) { // ADR 0372
        return false;
    }
    note_set_change(before, master_fader_.level_db(), set_change_master);
    return true;
}

Engine::TrackStatus Engine::track_status(std::size_t track) const
{
    TrackStatus s;
    if (track >= track_count_) {
        return s;
    }
    std::lock_guard lock(tracks_mutex_);
    const TrackListen& t = tracks_[track];
    s.source = t.source;
    s.monitor = t.monitor;
    s.buffer = t.buffer;
    return s;
}

std::size_t Engine::listen_frames() const
{
    std::lock_guard lock(tracks_mutex_);
    return listen_rate_ > 0.0 ? static_cast<std::size_t>(std::max(1.0, std::round(listen_seconds_ * listen_rate_)))
                              : 0;
}

// ---- Instruments (issue #29) -------------------------------------------------

bool Engine::select_track(std::size_t track) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    selected_track_.store(track, std::memory_order_relaxed);
    return true;
}

std::size_t Engine::held_snapshots() const noexcept
{
    std::size_t n = 0;
    for (const auto& in : instruments_) {
        n += in->held_count;
    }
    return n;
}

std::size_t Engine::held_pitch_sets() const noexcept
{
    std::size_t n = 0;
    for (const auto& in : instruments_) {
        n += in->held_sets_count[0] + in->held_sets_count[1];
    }
    return n;
}

void Engine::publish(std::size_t track, std::unique_ptr<const ProjectSnapshot> snapshot)
{
    if (!snapshot || track >= track_count_) {
        return;
    }
    master_gain_.store(snapshot->master_gain, std::memory_order_relaxed);
    std::lock_guard lock(shape_mutex_);
    publish_zone_locked(instrument(track), snapshot->zone);
}

bool Engine::clear_track_sound(std::size_t track)
{
    if (track >= track_count_) {
        return false;
    }
    {
        // take_mutex_ before shape_mutex_ (as the copier and set_take_sink):
        // a take being copied for the track can't land after the clear.
        std::lock_guard take_lock(take_mutex_);
        std::erase_if(pending_takes_, [track](const PendingTake& p) { return p.mark.track == track; });
        std::erase_if(landing_takes_, [track](const LandingTake& p) { return p.track == track; }); // issue #456
        last_takes_[track] = TakeInfo{}; // its kept take's sound goes with it
        std::lock_guard shape_lock(shape_mutex_);
        Instrument& in = instrument(track);
        if (in.given_set) { // never published: nothing to clear (and no RESUME paths to reserve)
            // Not publish(): the master gain stays (issue #92).
            publish_zone_locked(in, SamplerZone{});
        }
    }
    return push_command(Command::make_clear_track(static_cast<std::uint8_t>(track)));
}

void Engine::publish_zone_locked(Instrument& in, const SamplerZone& zone)
{
    pool_.reserve_zone(in.track); // the track's RESUME paths, once it has a zone (allocates)
    const SetTrack before = track_set_locked(in); // issue #136: the unsaved dot
    const std::shared_ptr<const Sample> old_sources[2] = {in.given_set ? in.given.zone.source : nullptr,
                                                          in.given_set ? in.given.zone.b.source : nullptr};
    const std::shared_ptr<const SpeechSound> old_speech[2] = {in.given.zone.speech, in.given.zone.b.speech}; // issue #350
    in.given.zone = zone;
    (void)follow_tempo_locked(in.given.zone); // KEEP PITCH plays at the song's tempo (issue #188)
    // Issue #168: an oscillator sound has no sample, so nothing is shaped,
    // analysed or cached for it.
    if (zone.osc.on()) {
        in.given.zone.sample = nullptr;
        in.given.zone.source = nullptr;
    }
    if (zone.b.osc.on()) {
        in.given.zone.b.sample = nullptr;
        in.given.zone.b.source = nullptr;
    }
    // Issue #196: a keymap sound has no sample of its own either (the
    // oscillator wins over a keymap).
    if (zone.osc.on()) {
        in.given.zone.keymap = nullptr;
    } else if (zone.keymap != nullptr) {
        in.given.zone.sample = nullptr;
        in.given.zone.source = nullptr;
    }
    if (zone.b.osc.on()) {
        in.given.zone.b.keymap = nullptr;
    } else if (zone.b.keymap != nullptr) {
        in.given.zone.b.sample = nullptr;
        in.given.zone.b.source = nullptr;
    }
    if (zone.osc.on()) {
        in.given.zone.speech = nullptr;
    } else if (zone.speech != nullptr) { // issue #350: nor has SPEECH, which wins over a keymap
        in.given.zone.sample = nullptr;
        in.given.zone.source = nullptr;
        in.given.zone.keymap = nullptr;
    }
    if (zone.b.osc.on()) {
        in.given.zone.b.speech = nullptr;
    } else if (zone.b.speech != nullptr) {
        in.given.zone.b.sample = nullptr;
        in.given.zone.b.source = nullptr;
        in.given.zone.b.keymap = nullptr;
    }
    share_speech_locked(in, old_speech);
    in.given_set = true;
    in.given_serial.fetch_add(1, std::memory_order_release);
    for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
        (void)plan_tempo_copies_locked(in, sound); // issue #339
        update_sound_locked(in, sound, old_sources[index(sound)]);
    }
    note_track_change_locked(in, before);
    (void)publish_current_locked(in);
}

void Engine::update_sound_locked(Instrument& in, SoundSlot sound, const std::shared_ptr<const Sample>& old_source)
{
    SoundState& s = in.sounds[index(sound)];
    SoundShaper& shaper = *in.shapers[index(sound)];
    const std::shared_ptr<const Sample>& source = given_source(in, sound);
    const bool new_source = source == nullptr || old_source != source;
    if (new_source) {
        reset_key_locked(in, sound); // a new sound: its root starts over (a root by hand too)
    }
    if (s.take_source != nullptr && source != s.take_source) {
        s.take_source = nullptr; // another sound: the kept take's root no longer follows the sound's
        s.take_source_id = 0;
    }
    if (new_source && source != nullptr && source == reloaded_.source) {
        take_up_reloaded_locked(in, sound); // a take read back from disk (issue #25)
    }
    SoundStretcher& stretcher = *in.stretchers[index(sound)];
    if (source == nullptr) {
        shaper.cancel();
        stretcher.cancel();
        s.rendered_source = nullptr;
        s.rendered = nullptr;
        s.stretched_source = nullptr;
        s.stretched = nullptr;
        s.playing_source = nullptr;
        s.playing_shape = ShapeReadout{};
        s.playing = sound == SoundSlot::b ? in.given.zone.b.sample : in.given.zone.sample;
        return;
    }
    const SoundShape& shape = sound == SoundSlot::b ? in.given.zone.b.shape : in.given.zone.shape;
    s.requested = read_shape(*source, shape);
    // KEEP PITCH (issue #188): a stretched copy for the request, once it
    // landed; any other one is dropped (a newer request cancels its render).
    if (s.stretched != nullptr && (s.stretched_source != source || !s.stretched_shape.same_render(s.requested))) {
        s.stretched_source = nullptr;
        s.stretched = nullptr;
    }
    if (!s.requested.stretch) {
        stretcher.cancel();
    }
    if (s.requested.as_is) {
        shaper.cancel();
        set_playing_locked(in, sound, source, s.requested);
        return;
    }
    if (s.requested.stretch && s.stretched == nullptr) { // issue #339: made ahead for a scene's tempo
        for (const TempoCopyState& c : s.copies) {
            if (c.sample != nullptr && c.source == source && c.shape.same_render(s.requested)) {
                s.stretched_source = source;
                s.stretched_shape = c.shape;
                s.stretched = c.sample;
            }
        }
    }
    if (s.requested.stretch) {
        if (s.stretched != nullptr) {
            shaper.cancel();
            stretcher.cancel();
            set_playing_locked(in, sound, s.stretched, s.stretched_shape);
            return;
        }
        stretcher.request(SoundStretcher::Job{source, s.requested});
        copy_plan_.fetch_add(1, std::memory_order_acq_rel); // before any copy made ahead (issue #339)
    }
    // Varispeed, or tape-style until the stretched copy is ready.
    const ShapeReadout tape = s.requested.tape();
    if (s.rendered != nullptr && s.rendered_source == source && s.rendered_shape.same_render(tape)) {
        shaper.cancel();
        set_playing_locked(in, sound, s.rendered, s.rendered_shape);
        return;
    }
    shaper.request(SoundShaper::Job{source, tape});
    // The same source: what plays stays (with the snapshot's other changes,
    // now). A new source: published when its render lands (shape_rendered).
}

void Engine::set_playing_locked(Instrument& in, SoundSlot sound, std::shared_ptr<const Sample> playing,
                                const ShapeReadout& shape)
{
    SoundState& s = in.sounds[index(sound)];
    s.playing_source = given_source(in, sound);
    s.playing_shape = shape;
    s.playing = std::move(playing);
    if (s.playing != s.analysed) {
        s.analysed = s.playing; // a new sound: find its key (the root in effect stays until then)
        s.analyzing = true;
        in.analyzers[index(sound)]->request(KeyAnalyzer::Job{s.playing, s.playing_source, shape.semitones});
    }
}

bool Engine::publish_current_locked(Instrument& in)
{
    if (!in.given_set) {
        return false;
    }
    for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
        const SoundState& s = in.sounds[index(sound)];
        if (given_source(in, sound) != nullptr && (s.playing == nullptr || s.playing_source != given_source(in, sound))) {
            return false; // a new source waits for its render
        }
    }
    auto snapshot = std::make_unique<ProjectSnapshot>(in.given);
    for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
        SoundState& s = in.sounds[index(sound)];
        SamplerSound shaped = sound_of(snapshot->zone, sound);
        if (shaped.source != nullptr) {
            shaped.sample = s.playing;
            shaped.shape_readout = s.playing_shape;
            const Root root = root_locked(in, sound);
            shaped.root_key = root.note;
            shaped.fine_tune_cents = root.cents == 0.0 ? 0.0 : -root.cents;
            s.published_note = shaped.root_key;
            s.published_fine = shaped.fine_tune_cents;
            shaped.tempo_copies = tempo_copies_locked(in, sound); // issue #339
            set_sound(snapshot->zone, sound, shaped);
        }
        if (shaped.keymap != nullptr) {
            // Issue #196, #251: its played and requested keys, within what
            // the other keymap sounds' plans leave of the shared budget.
            (void)in.caches[index(sound)]->set_keymap(shaped.keymap, keymap_budget_);
        } else {
            in.caches[index(sound)]->set_sound(shaped.sample, shaped.root_key, shaped.fine_tune_cents);
        }
    }
    in.exchange.publish(std::move(snapshot));
    for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
        post_key_locked(in, sound);
    }
    return true;
}

Engine::Root Engine::root_locked(const Instrument& in, SoundSlot sound) const noexcept
{
    return root_at_locked(in, sound, in.sounds[index(sound)].playing_shape.semitones);
}

Engine::Root Engine::root_at_locked(const Instrument& in, SoundSlot sound, double semitones) const noexcept
{
    const SoundState& s = in.sounds[index(sound)];
    // A pitch as a root: the nearest note, and the cents above it.
    const auto root_at = [](double pitch, RootOrigin origin) -> Root {
        const double note = std::clamp(std::round(pitch), 0.0, 127.0);
        return {static_cast<std::uint8_t>(note), (pitch - note) * 100.0, origin};
    };
    if (s.by_hand) {
        // Varispeed moves the pitch by exactly its semitones.
        return root_at(s.hand_pitch + (semitones - s.hand_semitones), RootOrigin::by_hand);
    }
    if (s.detected) {
        if (s.detection.known && semitones != s.playing_shape.semitones) { // issue #339: detected on another render
            return root_at(s.detection.note + std::round(s.detection.cents) / 100.0 + semitones - s.playing_shape.semitones,
                           RootOrigin::detected);
        }
        if (s.detection.known) {
            // Whole cents: a perfectly tuned sound keeps its root playing as is.
            return {s.detection.note, std::round(s.detection.cents), RootOrigin::detected};
        }
        // The original recording is taken to sit on C3 (ADR 0150): C3 plays
        // it at its own pitch at any speed; at 1x the root is C3 +0, as is.
        return root_at(60.0 + semitones, RootOrigin::unknown);
    }
    if (in.given_set) {
        const std::uint8_t note = sound == SoundSlot::b ? in.given.zone.b.root_key : in.given.zone.root_key;
        const double fine = sound == SoundSlot::b ? in.given.zone.b.fine_tune_cents : in.given.zone.fine_tune_cents;
        return {static_cast<std::uint8_t>(note & 127), -fine, RootOrigin::given};
    }
    return {60, 0.0, RootOrigin::given};
}

void Engine::reset_key_locked(Instrument& in, SoundSlot sound)
{
    SoundState& s = in.sounds[index(sound)];
    in.analyzers[index(sound)]->cancel();
    s.analysed = nullptr;
    s.analyzing = false;
    s.detected = false;
    s.detection = PitchDetection{};
    s.by_hand = false;
    s.key_posted = false;
}

void Engine::republish_root_locked(Instrument& in, SoundSlot sound)
{
    const SoundState& s = in.sounds[index(sound)];
    if (!keyed_locked(in, sound) || s.playing == nullptr || s.playing_source != given_source(in, sound)) {
        return;
    }
    const Root root = root_locked(in, sound);
    const double fine = root.cents == 0.0 ? 0.0 : -root.cents;
    if (root.note == s.published_note && fine == s.published_fine) {
        post_key_locked(in, sound); // the origin may have changed
        return;
    }
    if (!publish_current_locked(in)) {
        post_key_locked(in, sound); // the other sound waits for its render: published with it
    }
}

bool Engine::set_root_locked(Instrument& in, SoundSlot sound, double pitch)
{
    SoundState& s = in.sounds[index(sound)];
    if (!keyed_locked(in, sound) || s.playing == nullptr || !std::isfinite(pitch)) {
        return false;
    }
    const SetTrack before = track_set_locked(in); // issue #136: the unsaved dot
    s.by_hand = true;
    s.hand_pitch = std::clamp(pitch, 0.0, 127.0);
    s.hand_semitones = s.playing_shape.semitones;
    note_track_change_locked(in, before);
    republish_root_locked(in, sound);
    return true;
}

void Engine::post_key_locked(Instrument& in, SoundSlot sound) noexcept
{
    if (!keyed_locked(in, sound)) {
        return;
    }
    SoundState& s = in.sounds[index(sound)];
    const Root root = root_locked(in, sound);
    post_take_root_locked(in, sound, root);
    KeyEvent k{};
    k.root_note = root.note;
    k.origin = root.origin;
    k.analyzing = s.analyzing;
    k.detected = s.detected && s.detection.known;
    k.root_cents = static_cast<float>(root.cents);
    k.confidence = s.detected ? static_cast<float>(s.detection.confidence) : 0.0f;
    k.sound = static_cast<std::uint8_t>(index(sound));
    k.track = static_cast<std::uint8_t>(in.track);
    const KeyEvent& p = s.posted_key;
    if (s.key_posted && k.root_note == p.root_note && k.origin == p.origin && k.analyzing == p.analyzing &&
        k.detected == p.detected && k.root_cents == p.root_cents && k.confidence == p.confidence) {
        return;
    }
    s.posted_key = k;
    s.key_posted = true;
    if (!key_events_.try_push(Event::make_key(k))) {
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Engine::key_analysed(Instrument& in, SoundSlot sound, const KeyAnalyzer::Job& job, const PitchDetection& result)
{
    std::lock_guard lock(shape_mutex_);
    if (closing_.load() || !keyed_locked(in, sound) || given_source(in, sound) != job.source) {
        return; // the sound is another one now
    }
    // A result for an older render of the same source is still applied
    // (closer than what plays); the newer one follows.
    SoundState& s = in.sounds[index(sound)];
    s.detected = true;
    s.detection = result;
    s.analyzing = job.sound != s.analysed;
    if (s.by_hand) {
        post_key_locked(in, sound); // the root by hand stays
        return;
    }
    republish_root_locked(in, sound);
}

Engine::KeyStatus Engine::key_status(std::size_t track, SoundSlot sound) const
{
    KeyStatus s;
    const Instrument& in = instrument(track);
    s.analyses = in.analyzers[index(sound)]->stats();
    s.set_root_armed = set_root_armed_.load(std::memory_order_acquire) &&
                       static_cast<std::size_t>(set_root_sound_.load(std::memory_order_relaxed)) == index(sound);
    std::lock_guard lock(shape_mutex_);
    if (!keyed_locked(in, sound)) {
        return s;
    }
    const SoundState& state = in.sounds[index(sound)];
    const Root root = root_locked(in, sound);
    s.keyed = true;
    s.analyzing = state.analyzing;
    s.origin = root.origin;
    s.root_note = root.note;
    s.root_cents = root.cents;
    s.detected = state.detected;
    s.detection = state.detection;
    return s;
}

bool Engine::set_root(std::size_t track, std::uint8_t note, double cents, SoundSlot sound)
{
    if (track >= track_count_) {
        return false;
    }
    std::lock_guard lock(shape_mutex_);
    return set_root_locked(instrument(track), sound, static_cast<double>(note & 127) + cents / 100.0);
}

bool Engine::nudge_root(std::size_t track, int semitones, SoundSlot sound)
{
    if (track >= track_count_) {
        return false;
    }
    std::lock_guard lock(shape_mutex_);
    Instrument& in = instrument(track);
    const Root root = root_locked(in, sound);
    return set_root_locked(in, sound, static_cast<double>(root.note + semitones) + root.cents / 100.0);
}

bool Engine::set_root_cents(std::size_t track, double cents, SoundSlot sound)
{
    if (track >= track_count_) {
        return false;
    }
    std::lock_guard lock(shape_mutex_);
    Instrument& in = instrument(track);
    const Root root = root_locked(in, sound);
    return set_root_locked(in, sound, static_cast<double>(root.note) + cents / 100.0);
}

bool Engine::clear_root(std::size_t track, SoundSlot sound)
{
    if (track >= track_count_) {
        return false;
    }
    std::lock_guard lock(shape_mutex_);
    Instrument& in = instrument(track);
    SoundState& s = in.sounds[index(sound)];
    if (!s.by_hand) {
        return false;
    }
    s.by_hand = false;
    if (keyed_locked(in, sound)) {
        bump_set_revision(set_change_tracks); // issue #136: a root by hand is set state
    }
    republish_root_locked(in, sound);
    return true;
}

bool Engine::apply_pending_root()
{
    if (closing_.load()) {
        return false;
    }
    const int note = pending_root_note_.exchange(-1, std::memory_order_acquire);
    if (note < 0) {
        return false;
    }
    const SoundSlot sound = pending_root_sound_.load(std::memory_order_relaxed) == 1 ? SoundSlot::b : SoundSlot::a;
    std::lock_guard lock(shape_mutex_);
    if (closing_.load()) {
        return false; // the engine closed meanwhile (see ~Engine)
    }
    Instrument& in = instrument(pending_root_track_.load(std::memory_order_relaxed));
    const Root root = root_locked(in, sound);
    return set_root_locked(in, sound, static_cast<double>(note) + root.cents / 100.0);
}

void Engine::shape_rendered(Instrument& in, SoundSlot sound, const SoundShaper::Job& job,
                            std::shared_ptr<const Sample> rendered)
{
    std::lock_guard lock(shape_mutex_);
    if (!keyed_locked(in, sound) || given_source(in, sound) != job.source) {
        return; // the sound is something else now: dropped (freed here)
    }
    SoundState& s = in.sounds[index(sound)];
    s.rendered_source = job.source;
    s.rendered_shape = job.shape;
    s.rendered = std::move(rendered);
    if (s.playing != nullptr && s.playing_source == job.source &&
        (s.playing_shape.same_render(s.requested) || s.playing_shape.same_render(s.requested.tape()))) {
        // What plays already is what was asked for (e.g. back to an earlier
        // setting), or its tape-style render while a stretch is on its way.
        return;
    }
    set_playing_locked(in, sound, s.rendered, s.rendered_shape);
    (void)publish_current_locked(in);
}

void Engine::stretch_rendered(Instrument& in, SoundSlot sound, const SoundStretcher::Job& job,
                              std::shared_ptr<const Sample> rendered)
{
    std::lock_guard lock(shape_mutex_);
    SoundState& s = in.sounds[index(sound)];
    if (closing_.load() || !keyed_locked(in, sound) || given_source(in, sound) != job.source ||
        !job.shape.same_render(s.requested)) {
        return; // another sound or setting now: dropped (freed here); a newer request follows
    }
    s.stretched_source = job.source;
    s.stretched_shape = job.shape;
    s.stretched = std::move(rendered);
    set_playing_locked(in, sound, s.stretched, s.stretched_shape);
    (void)publish_current_locked(in);
}

bool Engine::follow_tempo_locked(SamplerZone& zone) const noexcept
{
    const double bpm = song_tempo_bpm();
    bool changed = false;
    for (SoundShape* shape : {&zone.shape, &zone.b.shape}) {
        if (shape->mode == TimeMode::bars && shape->keep_pitch && shape->tempo_bpm != bpm) {
            shape->tempo_bpm = bpm;
            changed = true;
        }
    }
    return changed;
}

bool Engine::follow_tempo()
{
    if (closing_.load() || song_tempo_bpm() == followed_tempo_bpm_.load(std::memory_order_relaxed)) {
        return false;
    }
    bool any = false;
    std::lock_guard lock(shape_mutex_);
    if (closing_.load()) {
        return false; // the engine closed meanwhile (see ~Engine)
    }
    followed_tempo_bpm_.store(song_tempo_bpm(), std::memory_order_relaxed);
    for (const auto& p : instruments_) {
        Instrument& in = *p;
        if (!in.given_set || !follow_tempo_locked(in.given.zone)) {
            continue;
        }
        any = true;
        in.given_serial.fetch_add(1, std::memory_order_release); // the UI copies the zone again
        for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
            (void)plan_tempo_copies_locked(in, sound); // issue #339
            update_sound_locked(in, sound, given_source(in, sound));
        }
        (void)publish_current_locked(in);
    }
    return any;
}

Engine::ShapeStatus Engine::shape_status(std::size_t track, SoundSlot sound) const
{
    ShapeStatus s;
    const Instrument& in = instrument(track);
    s.renders = in.shapers[index(sound)]->stats();
    s.stretches = in.stretchers[index(sound)]->stats();
    std::lock_guard lock(shape_mutex_);
    const SoundState& state = in.sounds[index(sound)];
    s.shaping = keyed_locked(in, sound);
    s.requested = state.requested;
    s.playing = state.playing_shape;
    s.up_to_date = s.shaping && state.playing != nullptr && state.playing_source == given_source(in, sound) &&
                   state.playing_shape.same_render(state.requested);
    s.stretching = s.shaping && state.requested.stretch && !s.up_to_date;
    s.stretch_progress = s.stretching ? s.stretches.progress : 0.0;
    return s;
}

std::optional<SamplerZone> Engine::track_zone(std::size_t track) const
{
    if (track >= track_count_) {
        return std::nullopt;
    }
    std::lock_guard lock(shape_mutex_);
    const Instrument& in = instrument(track);
    if (!in.given_set) {
        return std::nullopt;
    }
    return in.given.zone;
}

std::uint64_t Engine::track_zone_serial(std::size_t track) const noexcept
{
    if (track >= track_count_) {
        return 0;
    }
    return instrument(track).given_serial.load(std::memory_order_acquire);
}

std::shared_ptr<const Sample> Engine::playing_sound(std::size_t track, SoundSlot sound) const
{
    std::lock_guard lock(shape_mutex_);
    return instrument(track).sounds[index(sound)].playing;
}

bool Engine::render_shape_next()
{
    for (const auto& in : instruments_) {
        if (in->shapers[0]->render_next() || in->shapers[1]->render_next()) {
            return true;
        }
    }
    return render_stretch_next();
}

bool Engine::render_stretch_next()
{
    for (const auto& in : instruments_) {
        if (in->stretchers[0]->render_next() || in->stretchers[1]->render_next()) {
            return true;
        }
    }
    return render_tempo_copy_next() || analyse_world_next(); // issues #339, #420
}

bool Engine::render_stretch_next(std::size_t track, SoundSlot sound)
{
    return track < track_count_ && instrument(track).stretchers[index(sound)]->render_next();
}

bool Engine::render_shape_next(SoundSlot sound)
{
    for (const auto& in : instruments_) {
        if (in->shapers[index(sound)]->render_next()) {
            return true;
        }
    }
    return false;
}

bool Engine::render_shape_next(std::size_t track, SoundSlot sound)
{
    return track < track_count_ && instrument(track).shapers[index(sound)]->render_next();
}

bool Engine::wait_for_shape(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (const auto& in : instruments_) {
        for (const auto& s : in->shapers) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (!s->wait_until_idle(std::max(left, std::chrono::milliseconds{0}))) {
                return false;
            }
        }
        for (const auto& s : in->stretchers) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (!s->wait_until_idle(std::max(left, std::chrono::milliseconds{0}))) {
                return false;
            }
        }
    }
    return true;
}

bool Engine::analyze_key_next()
{
    for (const auto& in : instruments_) {
        if (in->analyzers[0]->analyze_next() || in->analyzers[1]->analyze_next()) {
            return true;
        }
    }
    return false;
}

bool Engine::analyze_key_next(SoundSlot sound)
{
    for (const auto& in : instruments_) {
        if (in->analyzers[index(sound)]->analyze_next()) {
            return true;
        }
    }
    return false;
}

bool Engine::analyze_key_next(std::size_t track, SoundSlot sound)
{
    return track < track_count_ && instrument(track).analyzers[index(sound)]->analyze_next();
}

bool Engine::wait_for_key(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (const auto& in : instruments_) {
        for (const auto& a : in->analyzers) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (!a->wait_until_idle(std::max(left, std::chrono::milliseconds{0}))) {
                return false;
            }
        }
    }
    return true;
}

void Engine::request_pitch_keys(std::size_t track, std::span<const std::uint8_t> notes)
{
    if (track >= track_count_) {
        return;
    }
    Instrument& in = instrument(track);
    in.caches[0]->request_keys(notes);
    int offset = 0;
    {
        std::lock_guard lock(shape_mutex_);
        offset = std::clamp(in.given.zone.b_offset_semitones, -SamplerZone::max_b_offset, SamplerZone::max_b_offset);
    }
    std::vector<std::uint8_t> b;
    b.reserve(notes.size());
    for (const std::uint8_t n : notes) {
        const int note = static_cast<int>(n) + offset;
        if (note >= 0 && note <= 127) {
            b.push_back(static_cast<std::uint8_t>(note));
        }
    }
    in.caches[1]->request_keys(b);
}

void Engine::render(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept
{
    render(nullptr, 0, outputs, channels, frames);
}

void Engine::render(const float* const* inputs, std::uint32_t in_channels, float* const* outputs,
                    std::uint32_t out_channels, std::uint32_t frames) noexcept
{
    AudioThreadScope scope(guard_);

    if (!prepared_) {
        for (std::uint32_t c = 0; c < out_channels; ++c) {
            if (outputs[c] != nullptr) {
                std::fill_n(outputs[c], frames, 0.0f);
            }
        }
        return;
    }

    if (inputs == nullptr) {
        in_channels = 0;
    }
    assert(frames <= max_block_size_ && "Engine::render: more frames than prepare()'s max_block_size");
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t n = std::min(max_block_size_, frames - done);
        render_block(inputs, in_channels, outputs, out_channels, done, n);
        done += n;
    }
}

void Engine::post_input_levels(const float* const* inputs, std::uint32_t in_channels, std::uint32_t offset,
                               std::uint32_t frames) noexcept
{
    for (std::uint32_t c = 0; c < in_channels; ++c) {
        const float* in = inputs[c];
        if (in == nullptr) {
            continue;
        }
        in += offset;
        float peak = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float a = in[i] < 0.0f ? -in[i] : in[i];
            peak = a > peak ? a : peak;
        }
        post(Event::make_input_level(c, peak, sample_time_));
    }
}

const PitchSet* Engine::acquire_pitch_set(Instrument& in, std::size_t cache) noexcept
{
    SnapshotExchange<PitchSet>& sets = in.caches[cache]->exchange();
    if (in.held_sets_count[cache] == in.held_capacity) {
        return sets.current(); // no room to hold the one we'd replace: swap later
    }
    const PitchSet* replaced = nullptr;
    const PitchSet* set = sets.acquire_keeping_replaced(replaced);
    if (replaced != nullptr) {
        in.held_sets[cache][in.held_sets_count[cache]++] = replaced;
    }
    return set;
}

const ProjectSnapshot* Engine::acquire_snapshot(Instrument& in) noexcept
{
    if (in.held_count == in.held_capacity) {
        return in.exchange.current(); // no room to hold the one we'd replace: swap later
    }
    const ProjectSnapshot* replaced = nullptr;
    const ProjectSnapshot* snapshot = in.exchange.acquire_keeping_replaced(replaced);
    if (replaced != nullptr) {
        in.held[in.held_count++] = replaced;
    }
    return snapshot;
}

void Engine::retire_unused_snapshots(Instrument& in) noexcept
{
    std::size_t i = 0;
    while (i < in.held_count) {
        if (!pool_.uses(in.held[i]) && !hear_pool_.uses(in.held[i]) && !audition_uses(in.held[i]) &&
            in.exchange.retire(in.held[i])) {
            in.held[i] = in.held[--in.held_count];
        } else {
            ++i;
        }
    }
    for (std::size_t c = 0; c < 2; ++c) {
        SnapshotExchange<PitchSet>& sets = in.caches[c]->exchange();
        i = 0;
        while (i < in.held_sets_count[c]) {
            if (!pool_.uses(in.held_sets[c][i]) && !hear_pool_.uses(in.held_sets[c][i]) &&
                sets.retire(in.held_sets[c][i])) {
                in.held_sets[c][i] = in.held_sets[c][--in.held_sets_count[c]];
            } else {
                ++i;
            }
        }
    }
}

void Engine::render_block(const float* const* inputs, std::uint32_t in_channels, float* const* outputs,
                          std::uint32_t channels, std::uint32_t out_offset, std::uint32_t frames) noexcept
{
    // Every track's instrument (issue #29): its zone and pitch sets for this
    // block, and its zone's settings to its voices. A track nothing was
    // ever published for has no snapshot and is skipped.
    for (const auto& p : instruments_) {
        Instrument& in = *p;
        const ProjectSnapshot* before = in.snapshot; // held until no voice plays from it: still there
        in.snapshot = acquire_snapshot(in);
        in.pitches[0] = acquire_pitch_set(in, 0);
        in.pitches[1] = acquire_pitch_set(in, 1);
        if (in.snapshot != nullptr) {
            const SamplerZone& zone = in.snapshot->zone;
            // REMOVE B (issue #436, ADR 0458): B taken away, its sounding
            // notes fade out (the steal fade); A's play on, at full level.
            if (before != nullptr && before != in.snapshot && has_sound(before->zone, SoundSlot::b) &&
                !has_sound(zone, SoundSlot::b)) {
                pool_.fade_b(in.track);
            }
            pool_.set_direction(in.track, zone);           // a change turns sounding notes around (issue #16), each sound's (#442)
            pool_.set_loop(in.track, zone);                // a moved loop moves under sounding notes (issue #22)
            pool_.set_balance(in.track, zone);             // the voices glide to a moved A/B balance (issue #17)
            pool_.set_envelope(in.track, zone);            // sounding notes follow a changed ADSR (issue #18)
            pool_.set_filter(in.track, zone);              // sounding notes glide to a moved filter (issue #24)
            pool_.set_osc(in.track, zone);                 // sounding oscillators follow OCT and cents (issue #168)
            pool_.set_speech(in.track, zone);              // and SPEECH its CORRECT (issue #351)
            pool_.set_fm(in.track, zone);                  // sounding notes follow the FM (issue #170)
            pool_.set_pitch_env(in.track, zone);           // and the pitch envelope (issue #333)
        }
    }
    for (std::size_t t = 0; t < track_count_; ++t) { // issue #296: the voices slide to a moved VARI
        const float vari = varis_[t].set.load(std::memory_order_relaxed);
        sound_mod_[t].vari = vari;
        pool_.set_vari(t, static_cast<double>(vari));
    }
    const float gain = master_gain_.load(std::memory_order_relaxed);
    // CUE (issue #52): live when its pair is within the outputs, past MAIN's.
    const std::uint32_t cue_first = cue_first_.load(std::memory_order_relaxed);
    const bool cue_before = cue_now_;
    cue_now_ = cue_first != cue_output_none && cue_first >= 2 && cue_first + 1 < channels &&
               outputs[cue_first] != nullptr && outputs[cue_first + 1] != nullptr;
    // Turning live (device start or restart, a pair chosen): a cued track
    // starts on CUE at once (issue #73), so MAIN never carries it. Switching CUE while live crossfades.
    cue_rose_ = cue_now_ && !cue_before;
    if (cue_rose_) { // nothing old in the delay
        std::fill(cue_line_.begin(), cue_line_.end(), 0.0f);
        cue_line_latency_ = limiter_.latency();
    }
    cue_live_.store(cue_now_, std::memory_order_relaxed);
    cue_used_ = false;
    // CLICK (issue #78): this block's click starts silent; export cuts one sounding.
    click_fill_ = 0;
    click_used_ = false;
    if (export_.load(std::memory_order_relaxed)) {
        click_left_ = 0;
    }
    click_on_cue_.store(click_to_cue(), std::memory_order_relaxed);
    // AUDITION (issue #105): likewise; export cuts it.
    audition_fill_ = 0;
    audition_used_ = false;
    if (export_.load(std::memory_order_relaxed)) {
        audition_[0].stop_now();
        audition_[1].stop_now();
    }
    hear_begin_block(frames); // issue #327: HEAR's block; export cuts it
    preview_begin_block(); // issue #449: the newest preview audio; export cuts it

    // MODULATION (issue #108): this block's sub-blocks, SEL resolved to the
    // selected track; evaluated as the frames are reached (mod_.advance).
    block_selected_ = selected_track_.load(std::memory_order_relaxed);
    mod_.begin_block(frames, block_selected_);
    mod_.set_scene_table(mod_scene_exchange_.acquire()); // issue #258: SCENE's per-scene values for this block
    sound_mod_begin_block(); // issue #114
    midi_fx_mod_begin_block(); // issue #115

    clock_->begin_block(frames);
    // Issue #109: synced LFOs and GRID ENVs follow the grid. Always, so a
    // modulator typed by this block's commands reads this block's grid
    // (issue #110).
    mod_.set_time(0, clock_->grid());
    drain_commands();
    // MIDI FX (issue #54): each chain takes up a change at the block's
    // first frame (a relaxed load when nothing changed).
    {
        const MidiFxTime t0 = midi_fx_time(sample_time_);
        std::size_t running = 0;
        std::size_t following = 0;
        for (std::size_t t = 0; t < track_count_; ++t) {
            midi_fx_[t]->sync(t0, midi_sinks_[t]);
            running += midi_fx_[t]->running() > 0 ? 1 : 0;
            following += midi_fx_[t]->follows_mod() ? 1 : 0;
        }
        midi_fx_running_ = running;
        midi_fx_following_ = following;
    }

    const TransportState at_start = clock_->state();
    tempo_bpm_.store(at_start.tempo_bpm, std::memory_order_relaxed);
    store_meter();
    transport_beat_position_.store(at_start.beat_position, std::memory_order_relaxed);
    transport_mode_.store(at_start.playing                             ? transport_playing
                          : at_start.armed || count_in_ != CountIn::none ? transport_armed // the count-in (issue #78)
                                                                          : transport_stopped,
                          std::memory_order_relaxed);
    // A waiting count-in counts the bars of the meter from the next bar line (ADR 0323).
    count_in_left_.store(count_in_ == CountIn::waiting    ? count_in_bars_now_ * std::max<std::uint32_t>(1, clock_->grid().next_beats_per_bar)
                         : count_in_ == CountIn::counting ? count_in_beats_
                                                          : 0u,
                         std::memory_order_relaxed);
    const double block_beat = clock_->grid().beat_position; // the grid at the block's first frame
    fx_beat_count_ = 0;
    add_fx_beats(0, block_beat, 0); // issue #337
    grid_beat_position_.store(block_beat, std::memory_order_relaxed);
    post(Event::make_playhead(at_start.sample_position, at_start.beat_position, sample_time_));
    post_input_levels(inputs, in_channels, out_offset, frames);
    post_voice_positions();
    const ListenSet* listen_set = listen_exchange_.acquire();
    listen_now_ = listen_set;
    clips_now_ = clip_store_.acquire(); // valid for this block only (issue #32)
    chain_now_ = chain_store_.acquire(); // before the scenes: its steps' scenes are in them (issue #145)
    scenes_now_ = scene_store_.acquire(); // valid for this block only (issue #58; launch: #59)

    float* left = mix_left_.data();
    float* right = mix_right_.data();
    std::fill_n(left, frames, 0.0f);
    std::fill_n(right, frames, 0.0f);
    // Track buses (issue #41): silent here (each block clears the ones it
    // used); the voices add into their track's bus.
    pool_.clear_touched();
    float** bus_lefts = bus_chunk_.data();
    float** bus_rights = bus_chunk_.data() + track_count_;

    std::uint32_t pos = 0;
    while (pos < frames) {
        const std::int64_t now = sample_time_ + pos;
        if (mod_.running() && pos > 0) {
            mod_.set_time(pos, clock_->grid()); // issue #109: the grid here, before this frame's notes
        }
        midi_fx_mod_update(); // issue #115: the MIDI FX take the last sub-block evaluated, before this frame's notes
        while (schedule_count_ > 0 && schedule_[schedule_count_ - 1].due <= now) {
            --schedule_count_;
            apply(schedule_[schedule_count_].command, now);
        }
        take_start_ramp(); // issue #339: an export's
        // Clip notes due at this frame, and where the next one falls (issue #32).
        std::uint32_t end = players_with_clip_ > 0 ? play_clips(pos, frames) : frames;
        // HEAR's notes due here, and its next one (issue #327).
        if (hear_.state != HearState::off) {
            end = std::min(end, hear_play(pos, frames));
        }
        // PREVIEW waiting for its quantize point (issue #449).
        if (preview_[0].state == PreviewState::waiting) {
            end = std::min(end, preview_wait(pos, frames));
        }
        // MIDI FX events due here, and where the next one falls (issue #54).
        if (midi_fx_running_ > 0) {
            end = std::min(end, midi_fx_advance(pos, frames));
        }
        post_voice_count(now);
        if (schedule_count_ > 0) {
            const std::int64_t next = schedule_[schedule_count_ - 1].due - sample_time_;
            if (next < static_cast<std::int64_t>(end)) {
                end = static_cast<std::uint32_t>(next);
            }
        }
        for (std::size_t t = 0; t < track_count_; ++t) {
            bus_lefts[t] = bus(t, 0) + pos;
            bus_rights[t] = bus(t, 1) + pos;
        }
        mod_.advance(end); // the sub-blocks this stretch reaches (issue #108)
        sound_mod_update(); // issue #114: the voices read them as they render
        pool_.render(bus_lefts, bus_rights, end - pos, now);
        for (const std::int64_t t : pool_.finished()) {
            --posted_voice_count_;
            post(Event::make_voice_count(posted_voice_count_, t));
        }
        if (hear_used_) {
            hear_render(pos, end, now); // issue #327: its own voices, into its own block
        }
        advance_clock(pos, end);
        pos = end;
    }
    for (std::size_t t = 0; t < track_count_; ++t) { // issue #296
        varis_[t].now.store(static_cast<float>(pool_.vari(t)), std::memory_order_relaxed);
    }
    mod_.advance(frames); // issue #108: every sub-block (the channels read them below)
    midi_fx_mod_update(); // issue #115: the block's last sub-block, which the next block starts with
    click_render(frames); // issue #78: the rest of the block's click
    audition_render(frames); // issue #105: the rest of the block's audition
    audition_end_block();    // an audition that ended lets go of its snapshot
    preview_render(frames);  // issue #449: the preview, into its own block
    hear_end_block(frames);  // issue #327: the track's Level and Pan; the status

    for (const auto& p : instruments_) {
        if (p->held_count > 0 || p->held_sets_count[0] > 0 || p->held_sets_count[1] > 0) {
            retire_unused_snapshots(*p);
        }
    }

    // Monitored inputs into their buses, every bus through its channel into
    // MAIN (left / right), the master gain (issue #41); the tracks listen.
    for (std::size_t t = 0; t < track_count_; ++t) {
        bus_used_[t] = pool_.touched(t) ? 1 : 0;
    }
    monitor(listen_set, inputs, in_channels, out_offset, frames);
    // PANIC HOLD (issue #53): a HOLD in this block starts the fade here (a
    // HOLD during a fade fades out again from where it is). The TRACK FX
    // tails (DELAY, REVERB) are on the buses, so they fade with them and
    // are reset under the silence (hush_step).
    if (hold_asked_) {
        hold_asked_ = false;
        hush_ = Hush::out;
        hush_gain_.start(0.0f, hush_frames_);
        panic_holding_.store(true, std::memory_order_relaxed);
    }
    // TRACK FX (issue #42): each bus through its chain, in place, before
    // its channel. An empty chain leaves the bus alone; a chain with a tail
    // may sound on a silent bus.
    // Synced effects follow the grid over the block (issue #43).
    // Issue #217: with the transport (DELAY's and REVERB's Tail on Stop, #218).
    // SPECTRUM (issue #223): PRE taps read the buses before their chains.
    if (analysis_pre_ > 0) {
        write_analysis_taps(AnalysisPoint::track_pre, nullptr, nullptr, frames);
    }
    const GridState fx_grid = clock_->grid(); // ADR 0323: the meter, for rates in bars
    const EffectTime fx_time{block_beat, frames > 0 ? (fx_grid.beat_position - block_beat) / frames : 0.0,
                             clock_->state().playing, fx_grid.beats_per_bar,
                             static_cast<double>(fx_grid.meter_beat),
                             fx_play_beat_, // issue #337: the rest, for CHOP
                             fx_beats_.data(),
                             static_cast<std::uint32_t>(fx_beat_count_),
                             0};
    // COMP's KEY (issue #256, ADR 0300): key tracks run first, and leave
    // their bus after the chain in their key buffer (engine_fx_keys.cpp).
    const FxRateSources rate_sources{mod_.outputs(), mod_.outputs_stride()}; // Rate MOD (issue #302)
    plan_fx_order(frames);
    for (std::size_t i = 0; i < track_count_; ++i) {
        const std::size_t t = fx_order_[i];
        fx_keys_.self = t;
        fx_keys_.offset = 0;
        // Issue #115: a track whose TRACK FX are modulated runs them sub-block by sub-block.
        bool alive = false;
        if (!(mod_.any_target() && fx_process_modulated(t, frames, fx_time, alive))) {
            alive = fx_[t]->process(bus(t, 0), bus(t, 1), frames, bus_used_[t] != 0, fx_scratch_, fx_time, nullptr,
                                    &fx_keys_, &rate_sources);
        }
        if (alive) {
            bus_used_[t] = 1;
        }
        if (t < 32 && (key_wanted_ & (1u << t)) != 0) {
            write_key(t, frames);
        }
        // The track compressor (issue #47), after the chain, in place.
        // OFF: not run (bit-exact).
        // Issue #116: modulated, sub-block by sub-block.
        if (!comp_modulated(comps_[t], mod_.index().track_comp(t, 0), bus(t, 0), bus(t, 1), frames,
                            bus_used_[t] != 0)) {
            comps_[t].process(bus(t, 0), bus(t, 1), frames, bus_used_[t] != 0);
        }
    }
    if (hush_ != Hush::none) { // PANIC HOLD (issue #53): before MAIN and CUE
        hush_buses(frames);
    }
    mix_tracks(left, right, gain, frames);
    master(left, right, frames); // issue #51
    mod_end_block(frames); // issue #108
    if (hush_ != Hush::none) {
        hush_step(frames);
    }
    for (std::size_t t = 0; t < track_count_; ++t) {
        if (bus_used_[t] != 0) { // silent again for the next block
            std::fill_n(bus(t, 0), frames, 0.0f);
            std::fill_n(bus(t, 1), frames, 0.0f);
        }
    }
    listen(listen_set, inputs, in_channels, out_offset, left, right, frames);

    for (std::uint32_t c = 0; c < channels; ++c) {
        float* out = outputs[c];
        if (out == nullptr) {
            continue;
        }
        out += out_offset;
        if (channels == 1) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i] = (left[i] + right[i]) * 0.5f;
            }
        } else if (c < 2) {
            std::copy_n(c == 0 ? left : right, frames, out);
        } else if (cue_now_ && (c == cue_first || c == cue_first + 1)) { // issue #52
            std::copy_n(c == cue_first ? cue_left_.data() : cue_right_.data(), frames, out);
        } else {
            std::fill_n(out, frames, 0.0f);
        }
    }
    if (take_recording_ > 0) {
        take_rec_cap(sample_time_ + frames); // issue #98: a REC take stops at the take limit
    }
    sample_time_ += frames;
}

namespace {

float peak_of(const float* data, std::uint32_t frames) noexcept
{
    float peak = 0.0f;
    if (data != nullptr) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float a = data[i] < 0.0f ? -data[i] : data[i];
            peak = a > peak ? a : peak;
        }
    }
    return peak;
}

} // namespace

void Engine::monitor(const ListenSet* set, const float* const* inputs, std::uint32_t in_channels,
                     std::uint32_t in_offset, std::uint32_t frames) noexcept
{
    const auto input = [&](std::uint32_t c) -> const float* {
        return c < in_channels && inputs[c] != nullptr ? inputs[c] + in_offset : nullptr;
    };
    const std::size_t count = set != nullptr ? std::min(set->tracks.size(), track_count_) : 0;

    // Monitoring: input tracks only (a master track would feed back), into
    // the track's own bus (issue #41), after its voices.
    for (std::size_t t = 0; t < count; ++t) {
        const TrackListen& track = set->tracks[t];
        if (!track.monitor || track.source.kind != SourceKind::input) {
            continue;
        }
        const float* l = input(track.source.first_channel);
        const float* r = track.source.channels == 2 ? input(track.source.first_channel + 1) : l;
        float* bl = bus(t, 0);
        float* br = bus(t, 1);
        if (l != nullptr) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                bl[i] += l[i];
            }
            bus_used_[t] = 1;
        }
        if (r != nullptr) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                br[i] += r[i];
            }
            bus_used_[t] = 1;
        }
    }
}

void Engine::mix_track(std::size_t t, float* left, float* right, std::uint32_t offset, std::uint32_t n,
                       std::uint32_t frames) noexcept
{
    TrackChannel& c = channels_[t];
    CueRoute& route = cue_routes_[t];
    if (bus_used_[t] == 0) {
        c.skip(n);
        route.skip(n);
        return;
    }
    float* bl = bus(t, 0) + offset;
    float* br = bus(t, 1) + offset;
    left += offset;
    right += offset;
    if (!route.on_main()) {
        // On CUE or moving: the channel in place, then it splits between
        // MAIN and the CUE bus.
        c.apply(bl, br, n);
        if (!cue_used_) { // the whole block's CUE bus, silent before this
            std::fill_n(cue_left_.data(), frames, 0.0f);
            std::fill_n(cue_right_.data(), frames, 0.0f);
            cue_used_ = true;
        }
        route.split(bl, br, left, right, cue_left_.data() + offset, cue_right_.data() + offset, n);
    } else if (bus_in_place_) {
        // EXPORT stems (issue #158), POST taps (issue #223): in place, so the
        // bus holds what MAIN gets (the same samples mix_into adds).
        c.apply(bl, br, n);
        for (std::uint32_t i = 0; i < n; ++i) {
            left[i] += bl[i];
            right[i] += br[i];
        }
    } else {
        c.mix_into(bl, br, left, right, n);
    }
}

void Engine::mix_tracks(float* left, float* right, float gain, std::uint32_t frames) noexcept
{
    // Every channel, in track order: a used bus goes through Level / Pan /
    // MUTE into MAIN; a silent one only moves its ramp on. With every
    // channel at 0 dB, centred and not muted, MAIN is the buses' sum.
    // MODULATION (issue #108): a track whose Level or Pan is modulated goes
    // sub-block by sub-block (mix_track_modulated); the others, and every
    // track without modulation, as one stretch.
    const bool modulated = mod_.any_target();
    const bool any_solo = solo_count_.load(std::memory_order_relaxed) != 0;
    bus_in_place_ = stem_tap_.fn != nullptr || analysis_post_ > 0;
    for (std::size_t t = 0; t < track_count_; ++t) {
        // CUE (issue #52): a cued track goes to CUE while the pair is live
        // (else it stays on MAIN).
        const bool to_cue = cue_now_ && cue_on_[t].load(std::memory_order_relaxed);
        TrackChannel& c = channels_[t];
        // SOLO (issue #176, ADR 0203): while any track is soloed, the others
        // fade out like MUTE; a cued track is left to CUE as it is.
        c.set_solo_cut(any_solo && !to_cue && !c.soloed());
        if (modulated && mix_track_modulated(t, left, right, frames, to_cue)) {
            continue;
        }
        c.begin_block();
        cue_routes_[t].begin_block(to_cue, cue_rose_);
        mix_track(t, left, right, 0, frames, frames);
    }
    if (stem_tap_.fn != nullptr) { // EXPORT stems (issue #158): each bus holds its track's share of MAIN
        for (std::size_t t = 0; t < track_count_; ++t) {
            const bool used = bus_used_[t] != 0;
            stem_tap_.fn(stem_tap_.context, t, used ? bus(t, 0) : nullptr, used ? bus(t, 1) : nullptr, frames, gain);
        }
    }
    if (analysis_post_ > 0) { // issue #223: each bus holds its channel's output (on MAIN, or to CUE)
        write_analysis_taps(AnalysisPoint::track_post, nullptr, nullptr, frames);
    }

    if (gain != 1.0f) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] *= gain;
            right[i] *= gain;
        }
    }
}

void Engine::master(float* left, float* right, std::uint32_t frames) noexcept
{
    // The fixed COMP ▸ LIMIT (ADR 0066), each in place; OFF: not run.
    // Issue #116: COMP, LIMIT and the fader modulated, sub-block by sub-block.
    if (!comp_modulated(master_comp_, mod_.index().master(master_comp_slot, 0), left, right, frames, true)) {
        master_comp_.process(left, right, frames, true);
    }
    // CLICK on MAIN (issue #78): before LIMIT, which keeps it from clipping
    // and delays it with the music.
    if (click_used_ && !click_to_cue()) {
        const float* c = click_buf_.data();
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] += c[i];
            right[i] += c[i];
        }
    }
    // HEAR on MAIN (issue #327) when there is no CUE: as the CLICK.
    if (hear_used_ && !cue_now_) {
        hear_mix(left, right, frames);
    }
    // The master level's boost (its part above 0 dB, ADR 0372, 0376): before
    // the LIMIT, so the ceiling holds; the cut is the fader below.
    if (!master_boost_modulated(left, right, frames)) {
        apply_master_boost(left, right, frames, master_fader_.level_db());
    }
    if (!limiter_modulated(left, right, frames)) {
        limiter_.process(left, right, frames);
    }
    // AUDITION on MAIN (issue #105): at unity after LIMIT (heard as the sound
    // is, not delayed by the lookahead), before the master fader.
    if (audition_used_ && !cue_now_) {
        const float* al = audition_left_.data();
        const float* ar = audition_right_.data();
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] += al[i];
            right[i] += ar[i];
        }
    }
    // PREVIEW on MAIN (issue #449): as the audition.
    if (preview_used_ && !cue_now_) {
        const float* pl = preview_left_.data();
        const float* pr = preview_right_.data();
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] += pl[i];
            right[i] += pr[i];
        }
    }
    // CUE (issue #52): MAIN joins it here, after the limiter and before the
    // master fader.
    if (cue_now_) {
        cue(left, right, frames);
    }
    // SPECTRUM (issue #223): MAIN taps, after the limiter, before the fader.
    if (analysis_main_ > 0) {
        write_analysis_taps(AnalysisPoint::main, left, right, frames);
    }
    // The master fader: the master level's cut (its part below 0 dB; the
    // boost went before the LIMIT), metering MAIN after it.
    // The meter holds this block's peaks alone while the fader runs, then
    // the window's again.
    PeakMeter& m = master_fader_.meter;
    const float window_l = m.left;
    const float window_r = m.right;
    m.left = 0.0f;
    m.right = 0.0f;
    if (!master_fader_modulated(left, right, frames)) {
        master_fader_.begin_block(std::min(master_fader_.level_db(), 0.0f), master_fader_.pan());
        master_fader_.apply(left, right, frames);
    }
    // CLIP: a sample of this block over 0 dBFS latches it.
    if ((m.left > 1.0f || m.right > 1.0f) && !clip_.load(std::memory_order_relaxed)) {
        clip_.store(true, std::memory_order_relaxed);
        clip_post_ = true;
    }
    m.left = std::max(m.left, window_l);
    m.right = std::max(m.right, window_r);

    if (meter_interval_ > 0) {
        if (sample_time_ + frames >= meter_next_) {
            post_meters();
            while (meter_next_ <= sample_time_ + frames) {
                meter_next_ += meter_interval_;
            }
        }
    }
}

void Engine::cue(const float* main_left, const float* main_right, std::uint32_t frames) noexcept
{
    float* cl = cue_left_.data();
    float* cr = cue_right_.data();
    if (!cue_used_) { // no track on CUE in this block: its sum is silence
        std::fill_n(cl, frames, 0.0f);
        std::fill_n(cr, frames, 0.0f);
    }
    // CLICK on CUE (issue #78): with the cued tracks, so the delay below lines
    // it up with MAIN.
    if (click_used_ && click_to_cue()) {
        const float* c = click_buf_.data();
        for (std::uint32_t i = 0; i < frames; ++i) {
            cl[i] += c[i];
            cr[i] += c[i];
        }
    }
    // HEAR on CUE (issue #327): with the cued tracks, lined up with MAIN.
    if (hear_used_) {
        hear_mix(cl, cr, frames);
    }
    // Line the cued tracks up with MAIN: into the delay, then back out
    // output_latency() frames late. A latency change crossfades the old
    // delay into the new one over the block.
    const std::uint32_t n = cue_line_frames_;
    float* line_l = cue_line_.data();
    float* line_r = cue_line_.data() + n;
    std::uint32_t w = cue_line_w_;
    for (std::uint32_t i = 0; i < frames; ++i) {
        line_l[w] = cl[i];
        line_r[w] = cr[i];
        w = w + 1 == n ? 0 : w + 1;
    }
    const std::uint32_t latency = std::min(limiter_.latency(), n - frames);
    const std::uint32_t old_latency = std::min(cue_line_latency_, n - frames);
    // The frame `latency` before the block's first: (start - latency) mod n.
    const std::uint32_t start = cue_line_w_;
    std::uint32_t r = start >= latency ? start - latency : start + n - latency;
    if (old_latency == latency) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            cl[i] = line_l[r];
            cr[i] = line_r[r];
            r = r + 1 == n ? 0 : r + 1;
        }
    } else {
        std::uint32_t q = start >= old_latency ? start - old_latency : start + n - old_latency;
        const float step = 1.0f / static_cast<float>(frames);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float a = static_cast<float>(i + 1) * step; // to the new delay
            cl[i] = line_l[q] + (line_l[r] - line_l[q]) * a;
            cr[i] = line_r[q] + (line_r[r] - line_r[q]) * a;
            r = r + 1 == n ? 0 : r + 1;
            q = q + 1 == n ? 0 : q + 1;
        }
    }
    cue_line_w_ = w;
    cue_line_latency_ = latency;

    // AUDITION on CUE (issue #105): after the cued tracks' sum (not delayed:
    // nothing to line up with), before CUE MIX's blend and the CUE level.
    if (audition_used_) {
        const float* al = audition_left_.data();
        const float* ar = audition_right_.data();
        for (std::uint32_t i = 0; i < frames; ++i) {
            cl[i] += al[i];
            cr[i] += ar[i];
        }
    }
    // PREVIEW on CUE (issue #449): as the audition.
    if (preview_used_) {
        const float* pl = preview_left_.data();
        const float* pr = preview_right_.data();
        for (std::uint32_t i = 0; i < frames; ++i) {
            cl[i] += pl[i];
            cr[i] += pr[i];
        }
    }

    // CUE MIX: (1 - mix) x CUE + mix x MAIN, a moved mix ramping over the block.
    const float mix = cue_mix();
    const float from = cue_mix_seen_;
    cue_mix_seen_ = mix;
    if (from == mix) {
        if (mix == 0.0f) {
            // CUE alone, as it is.
        } else {
            const float keep = 1.0f - mix;
            for (std::uint32_t i = 0; i < frames; ++i) {
                cl[i] = cl[i] * keep + main_left[i] * mix;
                cr[i] = cr[i] * keep + main_right[i] * mix;
            }
        }
    } else {
        const float step = (mix - from) / static_cast<float>(frames);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float m = from + step * static_cast<float>(i + 1);
            cl[i] = cl[i] * (1.0f - m) + main_left[i] * m;
            cr[i] = cr[i] * (1.0f - m) + main_right[i] * m;
        }
    }

    // The CUE level (ramped; its meter is the CUE meter), then the safety
    // clamp at 0 dBFS: a headphone feed never goes past full scale.
    cue_fader_.begin_block();
    cue_fader_.apply(cl, cr, frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        cl[i] = std::clamp(cl[i], -1.0f, 1.0f);
        cr[i] = std::clamp(cr[i], -1.0f, 1.0f);
    }
}

void Engine::panic_now(bool hold, std::int64_t now) noexcept
{
    // The clips play on (ADR 0063, 0065): only their sounding notes end.
    for (std::size_t t = 0; t < players_.size(); ++t) {
        ClipPlayer& p = players_[t];
        while (p.sounding_count > 0) {
            clip_note_off(t, p, p.sounding_count - 1, now);
        }
    }
    // Every other voice (live notes), whatever its key does; every release
    // capped at panic_release_ms (issue #74), the clips' just released too.
    // HOLD stays as it was (ADR 0094): its own releases under its fade, then
    // the cut.
    pool_.release_all(now, hold ? UINT32_MAX : panic_release_frames_);
    midi_fx_panic(now);
    restart_live_words(); // issue #350
    // The audition (issue #105) fades out over its 5 ms from here.
    audition_render(static_cast<std::uint32_t>(now - sample_time_));
    audition_fade();
    hear_stop(now); // issue #327: HEAR stops
    preview_fade(); // issue #449: the preview fades out
    if (hold) {
        hold_asked_ = true; // the fade starts with this block's mix
    }
}

void Engine::clear_track_now(std::size_t track, std::int64_t now) noexcept
{
    if (track >= track_count_) {
        return;
    }
    if (track < players_.size()) { // its clip plays on (silent now); its sounding notes end
        ClipPlayer& p = players_[track];
        while (p.sounding_count > 0) {
            clip_note_off(track, p, p.sounding_count - 1, now);
        }
    }
    pool_.release_zone(track, now, panic_release_frames_); // click-free, as PANIC's
    if (hear_.state != HearState::off && hear_.track == track) {
        hear_stop(now); // issue #327: HEAR of the cleared sound stops
    }
    if (track < take_arms_.size() && take_arms_[track].armed) {
        take_arms_[track].armed = false;
        --armed_count_;
        post(Event::make_take_armed(static_cast<std::uint32_t>(track), false, 0, 0, now));
    }
    if (track < take_arms_.size() && take_arms_[track].recording) { // issue #98: a REC take ends, nothing kept
        take_arms_[track].recording = false;
        --take_recording_;
        post(Event::make_take_rec(static_cast<std::uint32_t>(track), false, false, take_arms_[track].rec_into, now));
    }
}

void Engine::hush_buses(std::uint32_t frames) noexcept
{
    // Every used bus x the same ramp (a copy of it per bus; hush_step()
    // moves the ramp itself on).
    for (std::size_t t = 0; t < track_count_; ++t) {
        if (bus_used_[t] == 0) {
            continue;
        }
        float* bl = bus(t, 0);
        float* br = bus(t, 1);
        GainRamp r = hush_gain_;
        std::uint32_t i = 0;
        for (; i < frames && r.left > 0; ++i) {
            const float g = r.target - r.step * static_cast<float>(--r.left); // lands on the target exactly
            bl[i] *= g;
            br[i] *= g;
        }
        if (i < frames && r.target != 1.0f) { // settled at 0 (a settled 1 leaves the rest alone)
            std::fill_n(bl + i, frames - i, 0.0f);
            std::fill_n(br + i, frames - i, 0.0f);
        }
    }
}

void Engine::hush_step(std::uint32_t frames) noexcept
{
    hush_gain_.skip(frames);
    switch (hush_) {
    case Hush::none:
        break;
    case Hush::out:
        if (hush_gain_.left == 0) {
            hush_ = Hush::silent; // the next block is wholly silent
        }
        break;
    case Hush::silent:
        // A whole block of silent tracks (their DELAYs and REVERBs on the
        // buses faded with them). Everything downstream is quiet:
        // cut the voices and reset every state at once, then fade back in.
        pool_.cut_all();
        hear_pool_.cut_all(); // issue #327
        for (std::size_t t = 0; t < track_count_; ++t) {
            fx_[t]->reset_effects();
            comps_[t].reset_gain();
        }
        master_comp_.reset_gain();
        limiter_.reset(); // its own 5 ms fade, an empty line, back in
        hush_ = Hush::in;
        hush_gain_.start(1.0f, hush_frames_);
        break;
    case Hush::in:
        if (hush_gain_.left == 0) {
            hush_ = Hush::none;
            panic_holding_.store(false, std::memory_order_relaxed);
        }
        break;
    }
}

void Engine::post_meters() noexcept
{
    const std::int64_t at = sample_time_; // the block's first frame (the window ends within it)
    const auto post_one = [&](std::uint32_t channel, PeakMeter& m) {
        const bool sound = m.left > 0.0f || m.right > 0.0f;
        if (sound || m.posted_sound) {
            post(Event::make_meter(channel, m.left, m.right, at));
        }
        m.posted_sound = sound;
        m.left = 0.0f;
        m.right = 0.0f;
    };
    std::array<FxSlotMeter, fx_slot_count> slots{};
    for (std::size_t t = 0; t < track_count_; ++t) {
        // Per effect (issue #62): each slot's output after its Mix, then
        // the channel's.
        const std::size_t n = fx_[t]->take_meters(slots);
        for (std::size_t i = 0; i < n; ++i) {
            post(Event::make_meter(static_cast<std::uint32_t>(t), slots[i].left, slots[i].right, at, slots[i].slot));
        }
        // COMP and GATE slots' gain reduction (issues #255, #335): dB, as the channel COMP's.
        const std::size_t g = fx_[t]->take_gr_meters(slots);
        for (std::size_t i = 0; i < g; ++i) {
            post(Event::make_meter(static_cast<std::uint32_t>(t), slots[i].left, slots[i].right, at,
                                   MeterEvent::fx_gr(slots[i].slot), slots[i].open));
        }
        // The compressor's gain reduction (issue #47): dB, not a peak.
        float gr_max = 0.0f;
        float gr_now = 0.0f;
        if (comps_[t].take_meter(gr_max, gr_now)) {
            post(Event::make_meter(static_cast<std::uint32_t>(t), gr_max, gr_now, at, MeterEvent::compressor_gr));
        }
        post_one(static_cast<std::uint32_t>(t), channels_[t].meter);
    }
    // MASTER (issue #51): the compressor's and the limiter's gain reduction
    // (dB), CLIP if it latched in this window, then MAIN after the fader.
    {
        float gr_max = 0.0f;
        float gr_now = 0.0f;
        if (master_comp_.take_meter(gr_max, gr_now)) {
            post(Event::make_meter(MeterEvent::main_channel, gr_max, gr_now, at, MeterEvent::compressor_gr));
        }
        if (limiter_.take_meter(gr_max, gr_now)) {
            post(Event::make_meter(MeterEvent::main_channel, gr_max, gr_now, at, MeterEvent::limiter_gr));
        }
    }
    if (clip_post_) {
        post(Event::make_meter(MeterEvent::main_channel, master_fader_.meter.left, master_fader_.meter.right, at,
                               MeterEvent::clip));
        clip_post_ = false;
    }
    post_one(MeterEvent::main_channel, master_fader_.meter);
    post_one(MeterEvent::cue_channel, cue_fader_.meter); // issue #52: silent unless the pair is live
}

void Engine::listen(const ListenSet* set, const float* const* inputs, std::uint32_t in_channels,
                    std::uint32_t in_offset, float* left, float* right, std::uint32_t frames) noexcept
{
    const auto input = [&](std::uint32_t c) -> const float* {
        return c < in_channels && inputs[c] != nullptr ? inputs[c] + in_offset : nullptr;
    };
    const std::size_t count = set != nullptr ? set->tracks.size() : 0;

    // Listening: every live track writes its source's block.
    for (std::size_t t = 0; t < count; ++t) {
        const TrackListen& track = set->tracks[t];
        ListenBuffer* buffer = track.buffer.get();
        if (buffer == nullptr) {
            continue;
        }
        const float* data[2] = {nullptr, nullptr};
        if (track.source.kind == SourceKind::master) {
            data[0] = left;
            data[1] = right;
        } else {
            data[0] = input(track.source.first_channel);
            data[1] = track.source.channels == 2 ? input(track.source.first_channel + 1) : nullptr;
        }
        buffer->write(data, frames, sample_time_);
        const float peak_l = peak_of(data[0], frames);
        const float peak_r = buffer->channels() == 2 ? peak_of(data[1], frames) : peak_l;
        post(Event::make_track_level(static_cast<std::uint32_t>(t), peak_l, peak_r, sample_time_));
    }
}

void Engine::post_voice_count(std::int64_t now) noexcept
{
    const std::uint32_t active = pool_.active_voices();
    if (active != posted_voice_count_) {
        posted_voice_count_ = active;
        post(Event::make_voice_count(active, now));
    }
}
void Engine::post_voice_positions() noexcept
{
    if (voice_position_interval_ == 0 || sample_time_ < next_voice_positions_) {
        return;
    }
    // The next round on the rate's grid after this block's start.
    next_voice_positions_ = (sample_time_ / voice_position_interval_ + 1) * voice_position_interval_;
    // One event per sounding layer (issue #17: A and B of a voice each have
    // a playhead), A's first.
    std::uint32_t count = 0;
    for (std::size_t s = 0; s < pool_.voice_count(); ++s) {
        for (const SoundSlot layer : {SoundSlot::a, SoundSlot::b}) {
            count += pool_.info(s, layer).stage != AmpEnvelope::Stage::idle ? 1u : 0u;
        }
    }
    count = std::min<std::uint32_t>(count, VoicePositionEvent::max_count);
    if (count == 0) {
        if (posted_positions_ != 0) {
            post(Event::make_voice_position(VoicePositionEvent{0.0, 0, 0, 0, VoicePositionEvent::no_tape, 0, false},
                                            sample_time_));
        }
        posted_positions_ = 0;
        return;
    }
    std::uint32_t index = 0;
    for (std::size_t s = 0; s < pool_.voice_count() && index < count; ++s) {
        for (const SoundSlot layer : {SoundSlot::a, SoundSlot::b}) {
            const VoiceInfo v = pool_.info(s, layer);
            if (v.stage == AmpEnvelope::Stage::idle || index >= count) {
                continue;
            }
            // Tape left (issue #23), in milliseconds of real time.
            std::uint16_t tape = VoicePositionEvent::no_tape;
            if (v.keymap_zone >= 0) {
                tape = VoicePositionEvent::keymap_tape_of(v.keymap_zone); // issue #201: no tape on a keymap
            } else if (v.tape_left >= 0) {
                const double ms = std::round(static_cast<double>(v.tape_left) * 1000.0 / sample_rate_);
                tape = static_cast<std::uint16_t>(std::min(ms, static_cast<double>(VoicePositionEvent::keymap_tape - 1)));
            }
            // The slot, its track (issue #29) and the layer.
            const std::uint16_t voice = VoicePositionEvent::make_voice(s, v.zone, layer == SoundSlot::b);
            post(Event::make_voice_position(VoicePositionEvent{v.position, voice,
                                                               static_cast<std::uint8_t>(index++),
                                                               static_cast<std::uint8_t>(count), tape, v.note,
                                                               v.rate < 0.0},
                                            sample_time_));
        }
    }
    posted_positions_ = count;
}

void Engine::drain_commands() noexcept
{
    Command command{};
    while (true) {
        if (schedule_count_ == schedule_capacity_) {
            if (commands_.size_approx() > 0) {
                schedule_overflows_.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
        if (!commands_.try_pop(command)) {
            return;
        }
        const std::int64_t due = sample_time_ + command.sample_offset;
        // Sorted latest-first; a new command goes after (closer to the front
        // than) every command due at or before it, so equal due times keep
        // queue order. Live commands (offset 0) land at the back in O(1).
        std::size_t i = schedule_count_;
        while (i > 0 && schedule_[i - 1].due <= due) {
            --i;
        }
        for (std::size_t j = schedule_count_; j > i; --j) {
            schedule_[j] = schedule_[j - 1];
        }
        schedule_[i] = Scheduled{due, command};
        ++schedule_count_;
    }
}

void Engine::note_on(std::uint32_t track, std::uint8_t note, float velocity, std::int64_t now) noexcept
{
    Instrument& in = *instruments_[track];
    if (in.snapshot == nullptr) {
        return;
    }
    // Only the selected track may play un-cached keys live (ADR 0027): the
    // others play from their caches (or a stale copy) only.
    const bool selected = track == block_selected_;
    const SamplerZone& zone = in.snapshot->zone;
    take_note_tempo(pool_, zone); // issue #339
    const KeySource source = pool_.note_on(track, zone, selected && zone.may_play_uncached, in.snapshot,
                                           in.pitches[0], in.pitches[1], note, velocity, now, track_words_[track].words);
    const auto t = static_cast<std::uint8_t>(track);
    if (source == KeySource::live || source == KeySource::stale || source == KeySource::not_cached) {
        in.caches[0]->note_played(note); // no current copy: render it next
    }
    if (source == KeySource::not_cached) {
        ++keys_not_cached_;
        post(Event::make_key_not_cached(note, now, 0, t));
    }
    // B (issue #17), at its own note, in its own cache.
    const KeySource b = pool_.last_b_source();
    const std::uint8_t b_note = pool_.last_b_note();
    if (b == KeySource::live || b == KeySource::stale || b == KeySource::not_cached) {
        in.caches[1]->note_played(b_note);
    }
    if (b == KeySource::not_cached) {
        ++keys_not_cached_;
        post(Event::make_key_not_cached(b_note, now, 1, t));
    }
}

void Engine::breathe_ahead(std::uint32_t track, const Clip& clip, std::size_t j, std::int64_t ticks, double tick_frames,
                           std::int64_t now, std::int64_t lead_ticks) noexcept
{
    const Instrument& in = *instruments_[track];
    // Issue #416: a note started early (EARLY) breathes before its consonant.
    ticks -= lead_ticks;
    const double rest = static_cast<double>(static_cast<std::int64_t>(clip.rest_before(j)) - lead_ticks) * tick_frames;
    if (in.snapshot == nullptr || rest < SpeechBreath::rest_seconds * sample_rate_ - 0.5) {
        return;
    }
    const SamplerZone& zone = in.snapshot->zone;
    if (speech_of(zone, SoundSlot::a) == nullptr && speech_of(zone, SoundSlot::b) == nullptr) {
        return;
    }
    const ClipNote& n = clip.notes()[j];
    pool_.breathe_before(track, zone, SpeechNote{clip.text_id(), clip.note_syllable(j)},
                         static_cast<float>(n.velocity) / 127.0f,
                         now + std::llround(static_cast<double>(ticks) * tick_frames), rest, now);
}

std::int64_t Engine::early_ticks(std::uint32_t track, const Clip& clip, std::size_t j,
                                 double tick_frames) const noexcept
{
    const Instrument& in = *instruments_[track];
    if (in.snapshot == nullptr || midi_fx_[track]->running() != 0 || !(tick_frames > 0.0)) {
        return 0; // MIDI FX decide when a note sounds: at the note, as before
    }
    const double lead = pool_.speech_lead(track, in.snapshot->zone, SpeechNote{clip.text_id(), clip.note_syllable(j)});
    return lead > 0.0 ? std::llround(lead / tick_frames) : 0;
}

void Engine::clip_note_length(std::uint32_t track, std::int64_t ticks, double tick_frames) noexcept
{
    // Issue #415: known only where no MIDI FX decide when (and how often) the note sounds.
    const bool known = midi_fx_[track]->running() == 0 && tick_frames > 0.0 && ticks > 0;
    pool_.note_length(known ? static_cast<double>(ticks) * tick_frames : 0.0);
}

void Engine::legato_on(std::uint32_t track, std::uint8_t from, std::uint8_t note, float velocity,
                       std::uint32_t glide_frames, std::int64_t now) noexcept
{
    Instrument& in = *instruments_[track];
    if (in.snapshot == nullptr) {
        return;
    }
    const SamplerZone& zone = in.snapshot->zone;
    take_note_tempo(pool_, zone); // issue #339
    if (!pool_.legato(track, zone, in.snapshot, in.pitches[0], in.pitches[1], from, note, glide_frames, now)) {
        note_on(track, note, velocity, now); // nothing to glide from: a fresh note
        return;
    }
    // Issue #293 (ADR 0334): a layer that lands with no current copy of its
    // key stays on its shifter: the copy next, so the next landing (or a
    // fresh note) on it plays clean.
    for (std::size_t l = 0; l < 2; ++l) {
        if (const int key = pool_.legato_uncached(l); key >= 0) {
            in.caches[l]->note_played(static_cast<std::uint8_t>(key));
        }
    }
}

void Engine::TrackNoteSink::midi_fx_out(const MidiNote& note, std::int64_t now) noexcept
{
    engine->instrument_note(track, note, now);
}

void Engine::TrackNoteSink::midi_fx_step(std::size_t slot, const MidiFxStep& step, std::int64_t now) noexcept
{
    MidiFxStepEvent e{};
    e.step = step.index;
    e.steps = step.count;
    e.track = static_cast<std::uint8_t>(track);
    e.slot = static_cast<std::uint8_t>(slot);
    e.pitch = step.pitch;
    e.velocity = step.velocity;
    e.playing = step.playing;
    engine->post(Event::make_midi_fx_step(e, now));
}

void Engine::instrument_note(std::uint32_t track, const MidiNote& note, std::int64_t now) noexcept
{
    if (mod_.hears_notes()) { // issue #109: the track's notes after its MIDI FX, at their frame
        mod_.note(ModNote{track, note.pitch, note.velocity, note.on}, block_frame(now));
    }
    if (note.on && note.step != 0) {
        step_words(track, note.step); // issue #410: an ARP's step, the next syllable
    }
    if (note.legato()) { // GLIDE (ADR 0205)
        legato_on(track, static_cast<std::uint8_t>(note.glide_from & 127), note.pitch, note.velocity,
                  note.glide_frames, now);
    } else if (note.on) {
        note_on(track, note.pitch, note.velocity, now);
    } else {
        pool_.note_off(track, note.pitch, now);
    }
}

void Engine::track_note(std::uint32_t track, std::uint8_t note, float velocity, bool on, std::int64_t now) noexcept
{
    // Every note of a track goes through its MIDI FX chain (issue #54);
    // with none running, straight to the instrument.
    MidiFxChain& chain = *midi_fx_[track];
    const MidiNote n{note, on ? velocity : 0.0f, on};
    if (on) {
        track_words_[track].fresh = true; // issue #410: an ARP's next step says this note's syllable
    }
    if (chain.running() == 0) {
        chain.note(n, MidiFxTime{now}, midi_sinks_[track]); // counts it as held, out at once
        return;
    }
    chain.note(n, midi_fx_time(now), midi_sinks_[track]);
}

MidiFxTime Engine::midi_fx_time(std::int64_t now) const noexcept
{
    // The clock is at `now`: the render advances it up to each split.
    const GridState g = clock_->grid();
    const TransportState s = clock_->state();
    MidiFxTime t;
    t.now = now;
    t.sample_rate = sample_rate_ > 0.0 ? sample_rate_ : 48000.0;
    t.grid_beat = g.beat_position;
    const double tempo = g.tempo_bpm > 0.0 ? g.tempo_bpm : 120.0;
    t.beat_frames = g.beat_frames > 0 ? static_cast<double>(g.beat_frames) : 60.0 * t.sample_rate / tempo;
    t.frames_to_next_beat = g.frames_to_next_beat;
    t.next_beat = g.next_beat;
    t.beats_per_bar = g.beats_per_bar;
    t.meter_beat = g.meter_beat; // issue #437
    t.tempo_bpm = tempo;
    t.playing = s.playing;
    t.song_beat = s.playing ? s.beat_position : 0.0;
    return t;
}

std::uint32_t Engine::midi_fx_advance(std::uint32_t pos, std::uint32_t end) noexcept
{
    const std::int64_t now = sample_time_ + pos;
    MidiFxTime time = midi_fx_time(now);
    std::int64_t next = midi_fx_never;
    for (std::size_t t = 0; t < track_count_; ++t) {
        MidiFxChain& chain = *midi_fx_[t];
        if (chain.running() == 0 || chain.follows_mod()) {
            continue;
        }
        if (chain.next_due() <= now) {
            arp_velocity_update(t, pos);
            chain.advance(time, midi_sinks_[t]);
        }
        next = std::min(next, chain.next_due());
    }
    if (midi_fx_following_ > 0) { // issue #303
        mod_.advance(pos + 1); // the sub-block this frame is in
        midi_fx_mod_update();  // a note a rise plays takes this sub-block's values, as the rise is
        time.mod_high = mod_.high();
        for (std::size_t t = 0; t < track_count_; ++t) {
            MidiFxChain& chain = *midi_fx_[t];
            if (!chain.follows_mod()) {
                continue;
            }
            if (chain.next_due() <= now || chain.mod_wake()) {
                arp_velocity_update(t, pos);
                chain.advance(time, midi_sinks_[t]);
            }
            next = std::min(next, chain.next_due());
            if (chain.mod_wake()) {
                end = std::min(end, (pos / mod_sub_block + 1) * mod_sub_block);
            }
        }
    }
    if (next == midi_fx_never) {
        return end;
    }
    const std::int64_t frames_to = std::max<std::int64_t>(next - now, 1);
    return frames_to < static_cast<std::int64_t>(end - pos) ? pos + static_cast<std::uint32_t>(frames_to) : end;
}

void Engine::midi_fx_panic(std::int64_t now) noexcept
{
    for (std::size_t t = 0; t < midi_fx_.size(); ++t) {
        midi_fx_[t]->panic(&midi_sinks_[t], now); // latches off (ADR 0094); step strips go dark
    }
}

void Engine::midi_fx_release_holds(std::int64_t now) noexcept
{
    const MidiFxTime time = midi_fx_time(now);
    for (std::size_t t = 0; t < midi_fx_.size(); ++t) {
        if (midi_fx_[t]->running() > 0) {
            midi_fx_[t]->release_holds(time, midi_sinks_[t]);
        }
    }
}

void Engine::record_played(std::size_t track, std::uint8_t note, float velocity, bool on, std::int64_t now) noexcept
{
    // The clock is at `now` here: the render advances it up to each command's frame.
    const GridState g = clock_->grid();
    const TransportState s = clock_->state();
    PlayedEvent e;
    e.sample_time = now;
    e.beat = g.beat_position;
    e.playing = s.playing;
    e.song_beat = s.playing ? s.beat_position : 0.0;
    e.velocity = on ? velocity : 0.0f;
    e.pitch = note;
    e.on = on;
    played_[track]->write(e);
}

std::vector<PlayedNote> Engine::notes_played(std::size_t track, double from_beat, double to_beat) const
{
    if (track >= played_.size()) {
        return {};
    }
    std::vector<PlayedEvent> events;
    played_[track]->read(events);
    from_beat = std::max(from_beat, grid_beat_position() - played_window_beats());
    return pair_played_notes(events, from_beat, to_beat);
}

void Engine::apply(const Command& command, std::int64_t now) noexcept
{
    switch (command.type) {
    case CommandType::note_on:
    case CommandType::note_off: {
        // Where the note goes (issue #29): live input to the selected track,
        // its note off to the track its note on went to.
        const bool on = command.type == CommandType::note_on && command.payload.note_on.velocity > 0.0f;
        const auto note = static_cast<std::uint8_t>(
            (command.type == CommandType::note_on ? command.payload.note_on.note : command.payload.note_off.note) & 127);
        const std::uint8_t to =
            command.type == CommandType::note_on ? command.payload.note_on.track : command.payload.note_off.track;
        std::size_t track = 0;
        if (to != to_selected_track) {
            track = to;
        } else if (on) {
            track = block_selected_;
        } else {
            track = note_track_[note];
        }
        if (track >= track_count_) {
            break;
        }
        if (on) {
            if (set_root_armed_.load(std::memory_order_relaxed) &&
                set_root_armed_.exchange(false, std::memory_order_acq_rel)) {
                // SET ROOT: this note becomes the root of the track it goes to
                // (applied off this thread) and is not sounded; nor is its note off.
                swallowed_[note] = true;
                pending_root_sound_.store(set_root_sound_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                pending_root_track_.store(static_cast<std::uint32_t>(track), std::memory_order_relaxed);
                pending_root_note_.store(note, std::memory_order_release);
                post(Event::make_root_set(note, now, static_cast<std::uint8_t>(track)));
                break;
            }
            if (to == to_selected_track) {
                note_track_[note] = static_cast<std::uint8_t>(track);
            }
            record_played(track, note, command.payload.note_on.velocity, true, now); // issue #34: before MIDI FX
            live_words(track, now); // issue #350
            track_note(static_cast<std::uint32_t>(track), note, command.payload.note_on.velocity, true, now);
            break;
        }
        if (swallowed_[note]) {
            swallowed_[note] = false; // the SET ROOT note's own note off
            break;
        }
        record_played(track, note, 0.0f, false, now); // issue #34: before MIDI FX
        track_note(static_cast<std::uint32_t>(track), note, 0.0f, false, now);
        break;
    }
    case CommandType::set_parameter: {
        // Issue #111: live input's channel pressure and pitch bend go to the
        // selected track, as its notes do, for the NOTE modulators. No
        // processor parameters yet.
        const SetParameterCommand& p = command.payload.set_parameter;
        if (p.parameter == midi_pressure_parameter || p.parameter == midi_pitch_parameter) {
            const auto track = static_cast<std::uint32_t>(block_selected_);
            if (track < track_count_) {
                if (p.parameter == midi_pressure_parameter) {
                    mod_.pressure(track, p.value, block_frame(now));
                } else {
                    mod_.bend(track, p.value, block_frame(now));
                }
            }
        }
        break;
    }
    case CommandType::transport: {
        bool changed = false;
        if (command.payload.transport.action == TransportAction::start) {
            changed = start_transport(command.payload.transport.count_in); // with the count-in (issue #78)
        } else {
            const bool counting = count_in_ != CountIn::none;
            count_in_ = CountIn::none;
            changed = clock_->stop() || counting;
        }
        if (changed) {
            post_transport(now);
        }
        if (changed && command.payload.transport.action == TransportAction::start) {
            // Issue #196: PLAY (armed or at once) starts every keymap's round
            // robin from its first zones, so a performance or export repeats.
            pool_.reset_round_robin();
            restart_live_words(); // issue #350: live notes from the first syllable
        }
        if (changed && command.payload.transport.action == TransportAction::stop) {
            stop_chain(now); // STOP stops the SONG CHAIN (issue #145)
            midi_fx_release_holds(now); // and lets go of GLIDE's HOLD (ADR 0205)
        }
        if (changed && !clock_->state().playing) {
            park_scene(now); // issue #59: the playing scene waits for the transport again
        }
        if (changed && players_with_clip_ > 0 && !clock_->state().playing) {
            // STOP: every clip note off here; the clips start again with the transport.
            for (std::size_t t = 0; t < players_.size(); ++t) {
                park_player(t, players_[t], now);
            }
        }
        if (changed && command.payload.transport.action == TransportAction::stop && rec_active_ > 0) {
            rec_transport_stopped(now); // issue #36: a pass stops here; an armed REC disarms
        }
        break;
    }
    case CommandType::set_tempo:
        if (clock_->set_tempo(command.payload.set_tempo.bpm)) {
            tempo_by_hand_ = true; // issue #339: it ends a scene's ramp
            scene_ramp_to_ = 0.0;
            scene_tempo_bpm_.store(0.0, std::memory_order_release);
            post_transport(now);
        }
        tempos_taken_.fetch_add(1, std::memory_order_acq_rel);
        break;
    case CommandType::set_beats_per_bar:
        // ADR 0323: from the grid's next bar line; the readout and a
        // transport event follow when it lands there (advance_clock).
        if (clock_->set_beats_per_bar(command.payload.set_beats_per_bar.beats_per_bar)) {
            next_beats_per_bar_.store(clock_->grid().next_beats_per_bar, std::memory_order_relaxed);
        }
        break;
    case CommandType::stop_take:
        if (command.payload.stop_take.rec) {
            take_rec_pressed(command.payload.stop_take.track, command.payload.stop_take.into, now); // issue #98
        } else {
            stop_pressed(command.payload.stop_take.track, command.payload.stop_take.into,
                         command.payload.stop_take.bars, now);
        }
        break;
    case CommandType::rec:
        rec_pressed(command.payload.rec.track, now);
        break;
    case CommandType::play_clip:
        if (command.payload.play_clip.track < players_.size()) {
            launch(command.payload.play_clip.track, command.payload.play_clip.clip, LaunchQuantize::immediate,
                   true, now);
        }
        break;
    case CommandType::launch_clip:
        if (command.payload.launch_clip.track < players_.size()) {
            launch(command.payload.launch_clip.track, command.payload.launch_clip.clip,
                   static_cast<LaunchQuantize>(command.payload.launch_clip.quantize), false, now);
        }
        break;
    case CommandType::repoint_clip:
        repoint_command(command.payload.repoint_clip, now);
        break;
    case CommandType::print_clip:
        print_command(command.payload.print_clip, now); // issue #446
        break;
    case CommandType::launch_scene:
        launch_scene_command(command.payload.launch_scene, now);
        break;
    case CommandType::chain:
        chain_command(command.payload.chain, now); // issue #145
        break;
    case CommandType::launch_cell:
        if (command.payload.launch_cell.track < players_.size()) {
            const LaunchCellCommand& c = command.payload.launch_cell;
            launch(c.track, c.clip, static_cast<LaunchQuantize>(c.quantize), false, now, false,
                   c.clip != no_clip ? static_cast<SceneId>(c.scene) : no_scene);
        }
        break;
    case CommandType::panic:
        panic_now(command.payload.panic.hold, now);
        break;
    case CommandType::clear_track:
        clear_track_now(command.payload.clear_track.track, now);
        break;
    case CommandType::audition:
        audition_command(command.payload.audition.serial, now); // issue #105
        break;
    case CommandType::modulation:
        mod_command(command.payload.modulation.serial); // issue #108
        break;
    case CommandType::analysis_tap:
        analysis_tap_command(command.payload.analysis_tap); // issue #223
        break;
    case CommandType::join_track:
        join_track_command(command.payload.join_track, now); // issue #232
        break;
    case CommandType::hear:
        hear_command(command.payload.hear, now); // issue #327
        break;
    }
}

void Engine::post_transport(std::int64_t now) noexcept
{
    const TransportState s = clock_->state();
    // A count-in (issue #78) reports armed.
    post(Event::make_transport(s.tempo_bpm, s.beats_per_bar, s.playing, s.armed || count_in_ != CountIn::none, now));
}

void Engine::store_meter() noexcept
{
    const GridState g = clock_->grid();
    beats_per_bar_.store(g.beats_per_bar, std::memory_order_relaxed);
    next_beats_per_bar_.store(g.next_beats_per_bar, std::memory_order_relaxed);
    meter_beat_.store(g.meter_beat, std::memory_order_relaxed);
}

// Issue #337: the beats from block frame `frame` (at grid beat `beat`) on, for
// CHOP (EffectTime::segments). The clock is `past` frames past that frame.
void Engine::add_fx_beats(std::uint32_t frame, double beat, std::uint32_t past) noexcept
{
    const GridState g = clock_->grid();
    const TransportState t = clock_->state();
    if (t.playing) {
        fx_play_beat_ = g.beat_position - t.beat_position;
    }
    const std::int64_t to_next = g.frames_to_next_beat > 0 ? g.frames_to_next_beat + past : 0;
    const double slope = to_next > 0 ? (static_cast<double>(g.next_beat) - beat) / static_cast<double>(to_next)
                                     : g.next_tempo_bpm / (60.0 * sample_rate_);
    if (fx_beat_count_ > 0 && fx_beats_[fx_beat_count_ - 1].frame == frame) {
        --fx_beat_count_; // a beat on the block's first frame
    }
    if (fx_beat_count_ < fx_beats_.size()) {
        fx_beats_[fx_beat_count_++] = {frame, beat, slope, g.beats_per_bar,
                                       std::max(static_cast<double>(g.meter_beat), fx_play_beat_)};
    }
}

void Engine::advance_clock(std::uint32_t pos, std::uint32_t end) noexcept
{
    // Each pass advances at least one frame, so a clock whose grid misbehaves
    // cannot hold the loop.
    while (pos < end) {
        const GridState g = clock_->grid();
        const std::int64_t to_beat = g.frames_to_next_beat;
        if (to_beat < 0 || to_beat >= static_cast<std::int64_t>(end - pos)) {
            break;
        }
        const auto at = pos + static_cast<std::uint32_t>(to_beat);
        post(Event::make_beat(static_cast<std::uint32_t>(g.next_bar()), g.next_beat_in_bar(),
                              g.next_boundary_beats_per_bar(), // ADR 0323: a new meter from its bar line
                              static_cast<float>(g.next_tempo_bpm), sample_time_ + at));
        if (g.next_beat_in_bar() == 0) {
            bar_lines_[bar_line_count_ % bar_history] = sample_time_ + at;
            ++bar_line_count_;
        }
        if (armed_count_ > 0) {
            take_beat(g, sample_time_ + at); // the countdown, and the keep at the bar line
        }
        if (rec_counting_ > 0) {
            rec_beat(g, sample_time_ + at); // issue #36: REC's countdown, its start and its stop at the bar line
        }
        // An armed transport starts on a bar line (issue #30): reported at its frame, after the beat.
        const TransportState before = clock_->state();
        const bool armed = g.next_beat_in_bar() == 0 && before.armed;
        clock_->advance(at + 1 - pos); // past the boundary's frame
        const bool started = armed && clock_->state().playing;
        add_fx_beats(at, static_cast<double>(g.next_beat), 1); // issue #337
        // ADR 0323: a new meter landed on this bar line.
        const bool new_meter = clock_->grid().beats_per_bar != g.beats_per_bar;
        if (new_meter) {
            store_meter();
        }
        const bool ramping = scene_ramp_to_ > 0.0; // issue #339: its tempo on every beat
        if (ramping && clock_->state().tempo_bpm == scene_ramp_to_) {
            scene_ramp_to_ = 0.0; // there
        }
        if (started || new_meter || ramping) {
            post_transport(sample_time_ + at);
        }
        // CLICK (issue #78): on this beat while the transport plays from it,
        // or while counting in, or in set_click_bars' bars (issue #357). The
        // count-in's last beat arms the clock, so the transport starts on the
        // next bar line as after PLAY.
        if (count_in_ != CountIn::none || before.playing || started ||
            click_bars_.load(std::memory_order_relaxed) != 0) {
            click_beat(g, at, before.playing || started);
            if (count_in_ == CountIn::counting && count_in_beats_ == 0) {
                count_in_ = CountIn::none;
                if (!clock_->start() && !clock_->state().armed) {
                    post_transport(sample_time_ + at); // a clock that refused: stopped
                }
            }
        }
        pos = at + 1;
    }
    if (pos < end) {
        clock_->advance(end - pos);
    }
}

// ---------------------------------------------------------------------------
// Clips (issue #32; see engine.hpp).

namespace {

// The clip's keys, so tracks other than the selected one have copies to play.
std::vector<std::uint8_t> clip_pitches(const ClipStore& store, ClipId clip)
{
    if (clip != no_clip) {
        if (const auto c = store.get(clip)) {
            return used_pitches(c->contents());
        }
    }
    return {};
}

} // namespace

bool Engine::play_clip(std::size_t track, ClipId clip)
{
    if (track >= players_.size()) {
        return false;
    }
    if (const std::vector<std::uint8_t> pitches = clip_pitches(clip_store_, clip); !pitches.empty()) {
        request_pitch_keys(track, pitches);
    }
    return push_command(Command::make_play_clip(static_cast<std::uint8_t>(track), clip));
}

bool Engine::launch_clip(std::size_t track, ClipId clip, LaunchQuantize quantize)
{
    if (track >= players_.size()) {
        return false;
    }
    if (const std::vector<std::uint8_t> pitches = clip_pitches(clip_store_, clip); !pitches.empty()) {
        request_pitch_keys(track, pitches);
    }
    return push_command(Command::make_launch_clip(static_cast<std::uint8_t>(track), clip, quantize));
}

bool Engine::launch_scene(SceneId scene, LaunchQuantize quantize)
{
    const std::shared_ptr<const Scene> s = scene != no_scene ? scene_store_.get(scene) : nullptr;
    if (s == nullptr) {
        return false;
    }
    plan_scene_tempos(); // issue #339: the clips' keys now
    for (std::size_t t = 0; t < s->slot_count() && t < players_.size(); ++t) {
        if (const std::vector<std::uint8_t> pitches = clip_pitches(clip_store_, s->slot(t)); !pitches.empty()) {
            request_pitch_keys(t, pitches);
        }
    }
    // The store's publish count now: the snapshot the audio thread needs.
    return push_command(Command::make_launch_scene(scene, scene_store_.generation(), quantize));
}

bool Engine::launch_cell(SceneId scene, std::size_t track, LaunchQuantize quantize)
{
    const std::shared_ptr<const Scene> s = scene != no_scene ? scene_store_.get(scene) : nullptr;
    if (s == nullptr || track >= players_.size()) {
        return false;
    }
    const ClipId clip = s->slot(track);
    if (const std::vector<std::uint8_t> pitches = clip_pitches(clip_store_, clip); !pitches.empty()) {
        request_pitch_keys(track, pitches);
    }
    // The slot's clip now, as launch_clip; the scene tags the track (an id
    // past 24 bits launches untagged).
    return push_command(Command::make_launch_cell(scene, static_cast<std::uint8_t>(track), clip, quantize));
}

bool Engine::stop_all(LaunchQuantize quantize)
{
    return push_command(Command::make_launch_scene(no_scene, 0, quantize));
}

SceneLaunchState Engine::scene_launch_state() const noexcept
{
    const std::uint64_t v = scene_state_.load(std::memory_order_acquire);
    SceneLaunchState s;
    s.playing = static_cast<SceneId>(v & 0xFFFFFFFFu);
    const auto pending = static_cast<std::uint32_t>(v >> 32);
    s.stop_pending = pending == stop_all_pending;
    s.pending = s.stop_pending ? no_scene : pending;
    return s;
}

void Engine::publish_scene_state() noexcept
{
    const std::uint32_t pending =
        scene_pending_.active ? (scene_pending_.scene != no_scene ? scene_pending_.scene : stop_all_pending) : 0u;
    scene_state_.store((static_cast<std::uint64_t>(pending) << 32) | scene_playing_, std::memory_order_release);
}

void Engine::post_scene(SceneId scene, SceneLaunchKind kind, LaunchQuantize quantize, std::int64_t now,
                        SceneLaunchSource source) noexcept
{
    post(Event::make_scene_launch(
        SceneLaunchEvent{scene, kind, static_cast<std::uint8_t>(quantize), static_cast<std::uint8_t>(source)}, now));
}

void Engine::launch_scene_command(const LaunchSceneCommand& c, std::int64_t now) noexcept
{
    ScenePending& sp = scene_pending_;
    const SceneId scene = c.scene;
    chain_hand_launch(scene == no_scene, now); // HELD, or STOP ALL stops the chain (issue #145)
    if (scene == no_scene) {
        hear_stop(now); // STOP ALL stops HEAR at once (issue #327)
    }
    if (sp.active && sp.scene != scene) {
        post_scene(sp.scene, SceneLaunchKind::cancelled, LaunchQuantize::project, now, sp.source); // replaced
    }
    sp.active = true;
    sp.resolved = false;
    sp.scene = scene;
    sp.generation = c.generation;
    sp.quantize = static_cast<LaunchQuantize>(c.quantize);
    sp.source = SceneLaunchSource::hand;
    sp.resumed = false;
    resolve_scene_launch(now);
    if (sp.active && !sp.resolved) {
        // Its scene isn't in this block's snapshot yet: the tracks that
        // followed the launch it replaced follow nothing meanwhile.
        for (std::size_t t = 0; t < players_.size(); ++t) {
            ClipPlayer& p = players_[t];
            if (p.pending && p.follows) {
                p.pending = false;
                p.follows = false;
                post_launch(t, p.pending_clip, ClipLaunchKind::cancelled, LaunchQuantize::project, now);
            }
        }
        count_players();
        publish_scene_state();
    }
}

void Engine::resolve_scene_launch(std::int64_t now) noexcept
{
    ScenePending& sp = scene_pending_;
    if (!sp.active || sp.resolved) {
        return;
    }
    const Scene* s = nullptr;
    if (sp.scene != no_scene) {
        s = scenes_now_ != nullptr ? scenes_now_->find(sp.scene) : nullptr;
        if (s == nullptr) {
            // A snapshot as new as the command's (24-bit wrap) without it:
            // deleted since. Older: not there yet, wait.
            const bool new_enough =
                scenes_now_ != nullptr && ((scenes_now_->generation() - sp.generation) & 0xFFFFFFu) < 0x800000u;
            if (new_enough) {
                sp.active = false;
                post_scene(sp.scene, SceneLaunchKind::cancelled, LaunchQuantize::project, now);
                count_players();
                publish_scene_state();
            }
            return;
        }
    }
    // The point: asked for, else the scene's own, else the project's.
    LaunchQuantize q = sp.quantize;
    if (q == LaunchQuantize::project || q > LaunchQuantize::immediate) {
        q = s != nullptr ? s->contents().quantize : LaunchQuantize::project;
        if (q == LaunchQuantize::project || q > LaunchQuantize::immediate) {
            q = launch_quantize();
        }
    }
    sp.quantize = q;
    sp.resolved = true;
    if (sp.scene == no_scene && scene_playing_ == no_scene) {
        bool playing = false;
        for (const ClipPlayer& p : players_) {
            playing = playing || p.clip != no_clip;
        }
        if (!playing) {
            // STOP ALL with nothing playing: every pending launch is cancelled,
            // and there is nothing to wait for.
            sp.active = false;
            post_scene(no_scene, SceneLaunchKind::cancelled, LaunchQuantize::project, now);
            for (std::size_t t = 0; t < players_.size(); ++t) {
                launch(t, no_clip, q, false, now, true);
            }
            midi_fx_release_holds(now); // STOP ALL lets go of GLIDE's HOLD here (ADR 0205)
            set_mod_scene(no_scene, now); // and SCENE modulators to DEFAULT (issue #258)
            count_players();
            publish_scene_state();
            return;
        }
    }
    post_scene(sp.scene, SceneLaunchKind::pending, q, now, sp.source);
    // Every track follows it: its slot's clip launches, an empty slot stops
    // the track (with nothing playing: its own pending launch is cancelled).
    for (std::size_t t = 0; t < players_.size(); ++t) {
        const ClipId slot = s != nullptr && t < s->slot_count() ? s->slot(t) : no_clip;
        launch(t, slot, q, false, now, true);
    }
    count_players();
    publish_scene_state();
}

void Engine::park_scene(std::int64_t now) noexcept
{
    hold_tempo_ramp(now); // issue #339
    set_mod_scene(no_scene, now); // issue #258: the transport stopped, SCENE modulators to DEFAULT
    if (scene_playing_ == no_scene) {
        return;
    }
    const SceneId was = scene_playing_;
    scene_playing_ = no_scene;
    post_scene(was, SceneLaunchKind::stopped, LaunchQuantize::project, now, scene_run_.source);
    if (!scene_pending_.active) {
        // It starts again with the transport, on its bar line; its tracks
        // follow it (park_player).
        scene_pending_.active = true;
        scene_pending_.resolved = true;
        scene_pending_.scene = was;
        scene_pending_.quantize = LaunchQuantize::bar;
        scene_pending_.resumed = true; // issue #339
        scene_pending_.source = scene_run_.source;
        post_scene(was, SceneLaunchKind::pending, LaunchQuantize::bar, now, scene_run_.source);
    }
    count_players();
    publish_scene_state();
}

void Engine::post_scene_position(const Scene& scene, std::uint32_t bars, std::int64_t now) noexcept
{
    bars = std::max(bars, 1u);
    ScenePositionEvent e{};
    e.scene = scene.id();
    e.bar = static_cast<std::uint16_t>(std::min<std::uint32_t>(scene_run_.bar % bars, 0xFFFFu));
    e.bars = static_cast<std::uint16_t>(std::min<std::uint32_t>(bars, 0xFFFFu));
    post(Event::make_scene_position(e, now));
}

void Engine::scene_bar_line(std::int64_t now) noexcept
{
    SceneRun& r = scene_run_;
    if (r.lead_in) {
        r.lead_in = false; // the end of a start off the bar line: bar 0 goes on
        return;
    }
    if (r.bar < std::numeric_limits<std::uint32_t>::max()) {
        ++r.bar;
    }
    const Scene* s = scenes_now_ != nullptr ? scenes_now_->find(scene_playing_) : nullptr;
    if (s == nullptr) {
        return; // deleted while it plays: it plays on, uncounted
    }
    // Read now: an edit of its length (or of an AUTO scene's clips) counts
    // from the next bar line. Past its length it goes on at bar 0 (a scene
    // loops until something else is launched; ADR 0170).
    const std::uint32_t bars = scene_bars(s->contents(), clips_now_, clock_->grid().beats_per_bar);
    if (r.bar >= bars) {
        r.bar = 0;
    }
    post_scene_position(*s, bars, now);
}

void Engine::count_players() noexcept
{
    std::uint32_t n = 0;
    for (const ClipPlayer& p : players_) {
        n += p.clip != no_clip || p.pending ? 1u : 0u;
    }
    n += scene_pending_.active ? 1u : 0u; // a scene launch waits (issue #59): play_clips runs
    n += scene_playing_ != no_scene ? 1u : 0u; // a scene plays (issue #60): play_clips counts its bar lines
    n += chain_.active ? 1u : 0u; // the SONG CHAIN plays (issue #145): play_clips counts its bar lines
    players_with_clip_ = n;
    // Called on every launch, stop, park and prepare(): the tracks' current clips change here.
    for (std::size_t t = 0; t < players_.size(); ++t) {
        publish_track_clip(t); // issue #35
    }
}

void Engine::publish_track_clip(std::size_t track) noexcept
{
    const ClipPlayer& p = players_[track];
    SharedTrackClip& s = track_clips_[track];
    const ClipId playing = p.clip != no_clip && p.started ? p.clip : no_clip;
    const ClipId pending = p.pending ? p.pending_clip : (p.clip != no_clip && !p.started ? p.clip : no_clip);
    // The scene each came from (issue #59).
    const SceneId scene = playing != no_clip ? p.scene : no_scene;
    const SceneId pending_scene = p.pending ? (p.follows ? scene_pending_.scene : p.pending_cell)
                                            : (pending != no_clip ? p.scene : no_scene);
    if (s.playing.load(std::memory_order_relaxed) == playing && s.pending.load(std::memory_order_relaxed) == pending &&
        s.origin_beat.load(std::memory_order_relaxed) == p.origin_beat &&
        s.repoints.load(std::memory_order_relaxed) == p.repoints_done &&
        s.scene.load(std::memory_order_relaxed) == scene && s.pending_scene.load(std::memory_order_relaxed) == pending_scene) {
        return; // unchanged
    }
    // Seqlock writer (one writer: never waits).
    const std::uint32_t seq = s.seq.load(std::memory_order_relaxed);
    s.seq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    s.playing.store(playing, std::memory_order_relaxed);
    s.pending.store(pending, std::memory_order_relaxed);
    s.origin_beat.store(p.origin_beat, std::memory_order_relaxed);
    s.repoints.store(p.repoints_done, std::memory_order_relaxed);
    s.scene.store(scene, std::memory_order_relaxed);
    s.pending_scene.store(pending_scene, std::memory_order_relaxed);
    s.seq.store(seq + 2, std::memory_order_release);
}

TrackClip Engine::track_clip(std::size_t track) const noexcept
{
    TrackClip c;
    if (track >= players_.size()) {
        return c;
    }
    const SharedTrackClip& s = track_clips_[track];
    for (;;) {
        const std::uint32_t before = s.seq.load(std::memory_order_acquire);
        if ((before & 1u) != 0) {
            std::this_thread::yield(); // the audio thread is writing: a few stores
            continue;
        }
        c.playing = s.playing.load(std::memory_order_relaxed);
        c.pending = s.pending.load(std::memory_order_relaxed);
        c.origin_beat = s.origin_beat.load(std::memory_order_relaxed);
        c.repoints = s.repoints.load(std::memory_order_relaxed);
        c.scene = s.scene.load(std::memory_order_relaxed);
        c.pending_scene = s.pending_scene.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s.seq.load(std::memory_order_relaxed) == before) {
            return c;
        }
    }
}

void Engine::repoint_command(const RepointClipCommand& r, std::int64_t now) noexcept
{
    const std::size_t track = r.track;
    if (track >= players_.size()) {
        return;
    }
    ClipPlayer& p = players_[track];
    const ClipId from = r.from;
    const ClipId to = r.to;
    if (p.print_waiting) {
        // Issue #446: a print waiting goes first (the repoints are counted in
        // order): an undo of it (from the print) lets it go unlanded; any
        // other repoint lands it now.
        land_print(track, from != p.print_to, now);
    }
    if (p.repoint_count > 0) {
        if (from == p.repoint_to) { // a chain (an undo right after the copy): one repoint, from the first to the last
            p.repoint_to = to;
            ++p.repoint_count;
            try_repoint(track);
            return;
        }
        p.repoints_done += p.repoint_count; // superseded: left as it is
        p.repoint_count = 0;
    }
    p.repoint_from = from;
    p.repoint_to = to;
    p.repoint_count = 1;
    try_repoint(track);
}

void Engine::try_repoint(std::size_t track, bool force) noexcept
{
    ClipPlayer& p = players_[track];
    if (p.repoint_count == 0) {
        return;
    }
    const bool holds = p.clip == p.repoint_from || (p.pending && p.pending_clip == p.repoint_from);
    if (holds && p.repoint_from != p.repoint_to) {
        if (!force && (clips_now_ == nullptr || clips_now_->find(p.repoint_to) == nullptr)) {
            return; // its clip isn't in this block's snapshot yet: it keeps playing `from` meanwhile
        }
        // Only the id changes: the position, the phase, the sounding notes
        // and the step stay. The version check finds the sounding notes
        // again in the new clip at once (as after an edit).
        if (p.clip == p.repoint_from) {
            p.clip = p.repoint_to;
            p.version = 0; // versions start at 1: always checked
        }
        if (p.pending && p.pending_clip == p.repoint_from) {
            p.pending_clip = p.repoint_to;
        }
    }
    p.repoints_done += p.repoint_count;
    p.repoint_count = 0;
    publish_track_clip(track);
}

AddLastResult Engine::add_last(std::size_t track, const AddLastOptions& options)
{
    AddLastResult result;
    if (track >= players_.size()) {
        return result;
    }
    const TrackClip now = current_track_clip(track); // with repoints in flight (issue #39)
    const ClipId target = options.clip != no_clip ? options.clip : now.current();
    std::shared_ptr<const Clip> clip = target != no_clip ? clip_store_.get(target) : nullptr;
    // A new clip: whole bars of the set's meter (ADR 0323).
    const std::uint32_t beats = clip ? clip->beats() : clip_beats_for_bars(options.new_bars, set_meter());
    const StepLength step = clip ? clip->step() : options.new_step;
    const bool playing = clip && now.playing == clip->id();

    const AddLastWindow window = add_last_window(grid_beat_position(), beats, playing, now.origin_beat,
                                                 beats_per_bar(), static_cast<double>(meter_beat()));
    result.from_beat = window.from_beat;
    result.to_beat = window.to_beat;
    const double half_step = static_cast<double>(ticks_per_step(step)) / (2.0 * static_cast<double>(ticks_per_beat));
    const std::vector<PlayedNote> played = notes_played(track, window.from_beat - half_step, window.to_beat);
    std::vector<ClipNote> notes = place_played_notes(played, window, beats * ticks_per_beat, step);
    if (notes.empty()) {
        return result; // nothing played: nothing changes
    }
    result.added = notes.size();

    if (clip) {
        ClipContents contents = clip->contents();
        // Overdub: the new notes after the old, so a new note on an old one's tick wins.
        contents.notes.insert(contents.notes.end(), notes.begin(), notes.end());
        if (!clip_store_.linked(clip->id())) {
            std::vector<std::uint32_t> tracks = clip_tracks(clip->id());
            if (clip_usage(clip->id()).used_besides(track)) {
                // Used elsewhere (issue #39): into a copy for this track, one copy step.
                const ClipId copy = copy_for(track, clip, normalize(std::move(contents)), true);
                if (copy == no_clip) {
                    return AddLastResult{};
                }
                result.clip = copy;
                result.copied_from = clip->id();
                tracks.erase(std::remove(tracks.begin(), tracks.end(), static_cast<std::uint32_t>(track)),
                             tracks.end());
                result.kept_by = std::move(tracks);
                result.previous_version = clip->version();
                result.previous = std::move(clip);
                const std::shared_ptr<const Clip> made = clip_store_.get(result.clip);
                result.version = made ? made->version() : 0;
                return result;
            }
        }
        if (!clip_store_.update(clip->id(), std::move(contents))) {
            return AddLastResult{};
        }
        result.clip = clip->id();
        clip_history_.push(clip, clip_store_.get(clip->id())); // one press, one undo step (issue #37)
        result.previous_version = clip->version();
        result.previous = std::move(clip);
    } else {
        ClipContents contents;
        contents.beats = beats;
        contents.step = step;
        contents.notes = std::move(notes);
        result.clip = clip_store_.create(std::move(contents));
        result.created = true;
    }
    const std::shared_ptr<const Clip> made = clip_store_.get(result.clip);
    result.version = made ? made->version() : 0;
    return result;
}

void Engine::post_launch(std::size_t track, ClipId clip, ClipLaunchKind kind, LaunchQuantize quantize,
                         std::int64_t now) noexcept
{
    post(Event::make_clip_launch(
        ClipLaunchEvent{clip, static_cast<std::uint8_t>(track), kind, static_cast<std::uint8_t>(quantize)}, now));
}

void Engine::launch(std::size_t track, ClipId clip, LaunchQuantize quantize, bool phase, std::int64_t now,
                    bool follow, SceneId cell) noexcept
{
    ClipPlayer& p = players_[track];
    const auto cancel = [&] {
        p.follows = false;
        if (p.pending) {
            p.pending = false;
            post_launch(track, p.pending_clip, ClipLaunchKind::cancelled, LaunchQuantize::project, now);
            count_players();
        }
    };
    if (phase && clip != no_clip && clip == p.clip) {
        cancel(); // play_clip of the clip that plays: it keeps playing (ADR 0063)
        return;
    }
    if (clip == no_clip && p.clip == no_clip) {
        cancel(); // a stop with nothing playing: only the pending launch goes
        return;
    }
    if (quantize == LaunchQuantize::project || quantize > LaunchQuantize::immediate) {
        // The clip's own (a stop: the playing clip's), else the project's.
        const Clip* c = clips_now_ != nullptr ? clips_now_->find(clip != no_clip ? clip : p.clip) : nullptr;
        quantize = c != nullptr ? c->quantize() : LaunchQuantize::project;
        if (quantize == LaunchQuantize::project || quantize > LaunchQuantize::immediate) {
            quantize = launch_quantize();
        }
    }
    p.pending = true;
    p.pending_phase = phase;
    p.pending_clip = clip;
    p.pending_quantize = quantize;
    p.follows = follow; // a launch of this track alone takes it out of a pending scene (issue #59)
    p.pending_cell = follow ? no_scene : cell; // issue #75
    count_players();
    post_launch(track, clip, ClipLaunchKind::pending, quantize, now);
}

void Engine::park_player(std::size_t track, ClipPlayer& p, std::int64_t now) noexcept
{
    if (p.clip == no_clip) {
        return;
    }
    const ClipId was = p.clip;
    stop_player(track, p, was, now);
    post_launch(track, was, ClipLaunchKind::stopped, LaunchQuantize::project, now);
    p.clip = no_clip;
    if (p.pending && p.pending_clip == no_clip) {
        p.pending = false; // a pending stop: done
        p.follows = false;
    } else if (!p.pending) {
        // It starts again with the transport (on its bar line), from its start.
        p.pending = true;
        p.pending_phase = true;
        p.pending_clip = was;
        p.pending_quantize = LaunchQuantize::bar;
        // With its scene, if that waits again (park_scene, issue #59).
        p.follows = scene_pending_.active && scene_pending_.resolved && p.scene != no_scene &&
                    p.scene == scene_pending_.scene;
        p.pending_cell = p.follows ? no_scene : p.scene; // a cell launch keeps its scene (issue #75)
        post_launch(track, was, ClipLaunchKind::pending, LaunchQuantize::bar, now);
    }
    count_players();
}

void Engine::clip_note_off(std::size_t track, ClipPlayer& p, std::uint32_t index, std::int64_t now) noexcept
{
    const ClipVoice v = p.sounding[index];
    track_note(static_cast<std::uint32_t>(track), v.pitch, 0.0f, false, now); // through MIDI FX (issue #54)
    p.sounding[index] = p.sounding[--p.sounding_count];
    post(Event::make_clip_note(ClipNoteEvent{p.clip, static_cast<std::uint8_t>(track), v.pitch, v.velocity, false},
                               now));
}

void Engine::post_clip_step(std::size_t track, const ClipPlayer& p, std::uint32_t step, std::uint32_t steps,
                            std::int64_t now) noexcept
{
    post(Event::make_clip_step(
        ClipStepEvent{p.clip, static_cast<std::uint16_t>(std::min<std::uint32_t>(step, ClipStepEvent::no_step)),
                      static_cast<std::uint16_t>(std::min<std::uint32_t>(steps, ClipStepEvent::no_step)),
                      static_cast<std::uint8_t>(track), static_cast<std::uint8_t>(p.sounding_count),
                      step != ClipStepEvent::no_step},
        now));
}

void Engine::stop_player(std::size_t track, ClipPlayer& p, ClipId clip, std::int64_t now) noexcept
{
    while (p.sounding_count > 0) {
        clip_note_off(track, p, p.sounding_count - 1, now);
    }
    if (p.started) {
        const ClipId was = p.clip;
        p.clip = clip; // the id the stop is reported with (no_clip: removed)
        post_clip_step(track, p, ClipStepEvent::no_step, 0, now);
        p.clip = was;
    }
    p.started = false;
    p.step = -1;
    pool_.cancel_breath(track, now); // issue #417: one drawn ahead of a note that won't come
    p.breath_tick = std::numeric_limits<std::int64_t>::min();
    p.early_on = std::numeric_limits<std::int64_t>::min(); // issue #416: weighed again
    p.early_tick = std::numeric_limits<std::int64_t>::min();
    p.early_fired = false;
}

namespace {

// Floor modulo for song ticks (which may precede a clip's origin).
std::int64_t clip_mod(std::int64_t tick, std::int64_t length) noexcept
{
    const std::int64_t m = tick % length;
    return m < 0 ? m + length : m;
}

} // namespace

std::uint32_t Engine::play_clips(std::uint32_t pos, std::uint32_t end) noexcept
{
    const std::int64_t now = sample_time_ + pos;
    for (std::size_t t = 0; t < players_.size(); ++t) {
        if (players_[t].repoint_count > 0) {
            try_repoint(t); // waiting for its clip to reach the snapshot (issue #39)
        }
    }
    if (scene_pending_.active && !scene_pending_.resolved) {
        resolve_scene_launch(now); // its scene wasn't in the snapshot yet (issue #59)
    }
    GridState g = clock_->grid();
    TransportState s = clock_->state();
    const bool at_beat = g.frames_to_next_beat == 0; // this frame is a beat boundary
    // An armed transport starts on this frame if it is a bar line (in advance_clock).
    const bool rolling = s.playing || (s.armed && at_beat && g.next_beat_in_bar() == 0);
    if (!rolling) {
        for (std::size_t t = 0; t < players_.size(); ++t) { // issue #446: stopped, a print lands at once
            const ClipPlayer& p = players_[t];
            if (p.print_waiting && clips_now_ != nullptr && clips_now_->find(p.print_to) != nullptr) {
                land_print(t, true, now);
            }
        }
        if (chain_.active && chain_.step != no_chain_step) {
            stop_chain(now); // a clock whose transport stopped on its own (issue #145)
        }
        park_scene(now); // (issue #59)
        for (std::size_t t = 0; t < players_.size(); ++t) {
            park_player(t, players_[t], now); // (a clock whose transport stopped on its own)
        }
        // Armed: be back at each beat to start on the bar line.
        if (s.armed && g.frames_to_next_beat > 0 && g.frames_to_next_beat < static_cast<std::int64_t>(end - pos)) {
            return pos + static_cast<std::uint32_t>(g.frames_to_next_beat);
        }
        return end;
    }

    // Issue #339: a scene landing inside a beat (launched at once) changes the
    // beat's length here, before the ticks are placed in it.
    const bool in_beat = !at_beat && scene_pending_.active && scene_pending_.resolved &&
                         scene_pending_.quantize == LaunchQuantize::immediate;
    if (const Scene* sc = in_beat && scenes_now_ != nullptr ? scenes_now_->find(scene_pending_.scene) : nullptr;
        sc != nullptr) {
        land_scene_tempo(*sc, scene_pending_.resumed, pos, now);
        g = clock_->grid();
        s = clock_->state();
    }

    // Where this frame is in song ticks (960 per transport beat). In a beat
    // of L frames starting at frame B, tick q of it sounds at B + ceil(q L / 960):
    // tick_now is the last tick due at this frame, tick_first the first.
    constexpr std::int64_t tpb = ticks_per_beat;
    std::int64_t beat = 0;   // the song beat the ticks below are in
    std::int64_t length = 1; // its frames
    std::int64_t into = 0;   // frames from its start to this frame
    std::int64_t tick_now = 0;
    std::int64_t tick_first = 0;
    if (at_beat) {
        beat = s.playing ? std::llround(s.beat_position) : 0; // starting here: beat 0
        tick_now = tick_first = beat * tpb;
    } else {
        length = g.beat_frames > 0 ? g.beat_frames
                                   : std::max<std::int64_t>(1, std::llround(60.0 * sample_rate_ / g.tempo_bpm));
        into = std::clamp<std::int64_t>(length - g.frames_to_next_beat, 1, length);
        beat = std::llround(s.beat_position - static_cast<double>(into) / static_cast<double>(length));
        tick_now = beat * tpb + into * tpb / length;
        tick_first = beat * tpb + (into - 1) * tpb / length + 1;
    }

    // Quantize points (issue #33): the grid's beat frames (a bar line: beat 0
    // of a bar). The transport's start is one (it starts on a bar line).
    const bool at_bar = at_beat && g.next_beat_in_bar() == 0;
    const auto due = [&](const ClipPlayer& p) {
        if (p.pending_phase || p.pending_quantize == LaunchQuantize::immediate) {
            return true;
        }
        return p.pending_quantize == LaunchQuantize::beat ? at_beat : at_bar;
    };

    std::int64_t next_event = std::numeric_limits<std::int64_t>::max();
    bool waiting = false; // a launch waits for a later beat
    bool changed = false;
    bool clip_stopped = false; // a track's clip stopped here, with none after it (issue #258)

    const auto scene_due = [&] {
        const LaunchQuantize q = scene_pending_.quantize;
        return scene_pending_.active && scene_pending_.resolved &&
               (q == LaunchQuantize::immediate || (q == LaunchQuantize::beat ? at_beat : at_bar));
    };
    // The SONG CHAIN's bar lines (issue #145): a step that has played its
    // bars launches the next here (due on this frame), or the chain ends and
    // the transport stops here.
    if (chain_.active && at_bar && chain_bar_line(now)) {
        return end;
    }
    // The playing scene's bar lines (issue #60, ADR 0170): where it is in
    // its length. Not on a frame a launch lands on: the scene playing ends
    // there.
    if (scene_playing_ != no_scene && at_bar && !scene_due()) {
        scene_bar_line(now);
    }

    // The pending scene launch (issue #59): one point for all its tracks.
    bool scene_fires = false;
    SceneId fired = no_scene;
    if (scene_pending_.active && scene_pending_.resolved) {
        if (scene_due()) {
            scene_fires = true;
            fired = scene_pending_.scene;
            scene_pending_.active = false;
            const SceneLaunchSource source = scene_pending_.source;
            if (scene_playing_ != no_scene) {
                post_scene(scene_playing_, SceneLaunchKind::stopped, LaunchQuantize::project, now, scene_run_.source);
            }
            scene_playing_ = fired;
            scene_run_ = SceneRun{0, !at_bar, source}; // issue #60: it counts from here
            if (fired == no_scene) {
                midi_fx_release_holds(now); // STOP ALL lands: GLIDE's HOLD lets go (ADR 0205)
            }
            set_mod_scene(fired, now); // issue #258: SCENE modulators follow it (STOP ALL: none)
            if (fired != no_scene) {
                mod_.scene_launch(block_frame(now)); // issue #109: LFOs set to SCENE restart here
                post_scene(fired, SceneLaunchKind::started, LaunchQuantize::project, now, source);
                if (const Scene* sc = scenes_now_ != nullptr ? scenes_now_->find(fired) : nullptr; sc != nullptr) {
                    if (!in_beat) {
                        land_scene_tempo(*sc, scene_pending_.resumed, pos, now); // issue #339: from this beat on
                    }
                    post_scene_position(*sc, scene_bars(sc->contents(), clips_now_, clock_->grid().beats_per_bar), now);
                }
            }
            publish_scene_state();
            if (source == SceneLaunchSource::chain) {
                chain_landed(at_bar, now); // the step starts here (issue #145)
            }
            changed = true;
        } else {
            waiting = true;
        }
    }
    if (scene_playing_ != no_scene || chain_.active) {
        waiting = true; // back at every beat: its bar lines (issue #60, #145)
    }

    for (std::size_t t = 0; t < players_.size(); ++t) {
        ClipPlayer& p = players_[t];
        if (p.pending) {
            if (p.follows ? scene_fires : due(p)) {
                // The launch (or stop) takes effect here: the clip playing
                // stops (its notes off), the new one starts at its tick 0
                // (play_clip, the transport's start: at the transport's phase).
                const bool from_scene = p.follows;
                p.pending = false;
                p.follows = false;
                changed = true;
                if (p.clip != no_clip) {
                    const ClipId was = p.clip;
                    stop_player(t, p, was, now);
                    post_launch(t, was, ClipLaunchKind::stopped, LaunchQuantize::project, now);
                }
                clip_stopped = clip_stopped || (p.clip != no_clip && p.pending_clip == no_clip);
                p.clip = p.pending_clip;
                p.started = false;
                p.scene = from_scene ? fired : p.pending_cell; // a cell launch: its scene (issue #75)
                p.pending_cell = no_scene;
                if (p.clip != no_clip) {
                    track_words_[t].live = false; // issue #350: live notes from its first syllable
                    p.origin = p.pending_phase ? 0 : tick_first;
                    post_launch(t, p.clip, ClipLaunchKind::started, LaunchQuantize::project, now);
                    if (from_scene) {
                        fx_[t]->restart(); // TREMOLO's On Scene Launch (ADR 0079): an atomic count
                    }
                }
            } else {
                waiting = true;
            }
        }
        // PRINT FX (issue #446): the print takes the clip's place at its next
        // loop start while it plays (its tick 0 there), at once otherwise;
        // once the print is in the snapshot.
        if (p.print_waiting && clips_now_ != nullptr && clips_now_->find(p.print_to) != nullptr) {
            const Clip* was = p.started && p.clip == p.print_from ? clips_now_->find(p.clip) : nullptr;
            if (was == nullptr) {
                land_print(t, true, now);
            } else {
                const auto was_len = static_cast<std::int64_t>(was->length_ticks());
                const std::int64_t loop = p.next_tick + clip_mod(p.origin - p.next_tick, was_len);
                if (loop <= tick_now) {
                    p.origin_beat += static_cast<double>(loop - p.origin) / static_cast<double>(tpb);
                    p.origin = loop;
                    land_print(t, true, now);
                } else {
                    next_event = std::min(next_event, loop);
                }
            }
        }
        if (p.clip == no_clip) {
            continue;
        }
        const Clip* clip = clips_now_ != nullptr ? clips_now_->find(p.clip) : nullptr;
        if (clip == nullptr) {
            // Removed (or not published yet): silent while no clip has this id.
            stop_player(t, p, no_clip, now);
            continue;
        }
        const auto len = static_cast<std::int64_t>(clip->length_ticks());
        const std::span<const ClipNote> notes = clip->notes();
        const auto track = static_cast<std::uint8_t>(t);
        const double tick_frames = 60.0 * sample_rate_ / std::max(g.tempo_bpm, 1.0) / static_cast<double>(tpb);

        if (!p.started || p.next_tick > tick_now + 1 || p.next_tick + tpb < tick_first) {
            // Joining (or the transport jumped: an outside clock): from this frame on.
            stop_player(t, p, p.clip, now);
            p.started = true;
            p.next_tick = tick_first;
            p.version = clip->version();
            // Where its tick 0 falls on the grid (issue #35): this frame is song tick ~tick_first.
            p.origin_beat = g.beat_position - static_cast<double>(tick_first - p.origin) / static_cast<double>(tpb);
            // Issue #424: song beat tick_first / tpb is this frame (to a tick).
            p.grid_offset =
                static_cast<double>(std::llround(g.beat_position - static_cast<double>(tick_first) / static_cast<double>(tpb)));
            track_words_[t].pass = std::numeric_limits<std::int64_t>::min();
            publish_track_clip(t);
        }

        if (p.version != clip->version()) {
            // An edit: find each sounding note again. Gone: its note off now;
            // still there: its end as it is now (an earlier end may be now).
            for (std::uint32_t i = p.sounding_count; i-- > 0;) {
                ClipVoice& v = p.sounding[i];
                const ClipNote* found = nullptr;
                for (std::size_t j = clip->first_note_at_or_after(v.start);
                     j < notes.size() && notes[j].start == v.start; ++j) {
                    if (notes[j].pitch == v.pitch) {
                        found = &notes[j];
                        break;
                    }
                }
                if (found == nullptr) {
                    clip_note_off(t, p, i, now);
                } else {
                    v.end = v.loop_base + static_cast<std::int64_t>(found->end());
                }
            }
            p.version = clip->version();
        }

        const auto offs_due = [&] {
            for (std::uint32_t i = p.sounding_count; i-- > 0;) {
                if (p.sounding[i].end <= tick_now) {
                    clip_note_off(t, p, i, now);
                }
            }
        };
        offs_due();

        // Note ons from next_tick to tick_now, loop by loop.
        std::int64_t from = p.next_tick;
        while (from <= tick_now) {
            const std::int64_t c = clip_mod(from - p.origin, len);
            const std::int64_t base = from - c;
            const std::int64_t last = std::min(len - 1, c + (tick_now - from));
            for (std::size_t j = clip->first_note_at_or_after(static_cast<ClipTick>(c));
                 j < notes.size() && static_cast<std::int64_t>(notes[j].start) <= last; ++j) {
                const ClipNote& n = notes[j];
                bool early = false; // issue #416: already started ahead of its tick (EARLY)
                for (std::uint32_t i = 0; i < p.sounding_count; ++i) {
                    if (p.sounding[i].pitch == n.pitch) { // never left hanging under a new one
                        early = p.sounding[i].loop_base == base && p.sounding[i].start == n.start;
                        if (!early) {
                            clip_note_off(t, p, i, now);
                        }
                        break;
                    }
                }
                if (early) {
                    continue;
                }
                track_words_[t].words = {clip->text_id(), clip->note_syllable(j)}; // issue #350
                track_words_[t].from_live = false;                                 // issue #410
                clip_note_length(static_cast<std::uint32_t>(t), base + static_cast<std::int64_t>(n.end()) - tick_now,
                                 tick_frames); // issue #415
                track_note(static_cast<std::uint32_t>(t), n.pitch, static_cast<float>(n.velocity) / 127.0f, true,
                           now); // through MIDI FX (issue #54)
                pool_.note_length(0.0);
                p.sounding[p.sounding_count++] =
                    ClipVoice{base + static_cast<std::int64_t>(n.end()), base, n.start, n.pitch, n.velocity};
                post(Event::make_clip_note(ClipNoteEvent{p.clip, track, n.pitch, n.velocity, true}, now));
            }
            from = base + last + 1;
        }
        p.next_tick = tick_now + 1;
        offs_due(); // a note shorter than this frame's ticks

        // The step at this frame (posted once per step, after its notes).
        const std::int64_t c_now = clip_mod(tick_now - p.origin, len);
        const auto step_ticks = static_cast<std::int64_t>(ticks_per_step(clip->step()));
        const std::int64_t step = c_now / step_ticks;
        // (Launched at once on a frame no tick falls on: its first step is
        // posted at its tick 0's frame, not the last step's now.)
        if (step != p.step && tick_now >= p.origin) {
            p.step = step;
            post_clip_step(t, p, static_cast<std::uint32_t>(step), static_cast<std::uint32_t>(len / step_ticks), now);
        }

        // This track's next event: a note off, the next note on, the next step.
        for (std::uint32_t i = 0; i < p.sounding_count; ++i) {
            next_event = std::min(next_event, p.sounding[i].end);
        }
        const std::int64_t base_now = tick_now - c_now;
        next_event = std::min(next_event, base_now + (step + 1) * step_ticks);
        if (!notes.empty()) {
            const std::size_t j = clip->first_note_at_or_after(static_cast<ClipTick>(c_now + 1));
            const std::int64_t next_on = j < notes.size() ? base_now + static_cast<std::int64_t>(notes[j].start)
                                                          : base_now + len + notes.front().start;
            next_event = std::min(next_event, next_on);
            const std::size_t jn = j < notes.size() ? j : 0;
            // Issue #416 (EARLY): the next note's lead, weighed once. Never
            // before this frame (a launch inside it: what is left), nor before
            // halfway from a note still sounding's start, nor over a note of
            // the same pitch still sounding (its end is kept); another pitch
            // sounds on under it, as its own voice.
            if (p.early_on != next_on) {
                p.early_on = next_on;
                p.early_fired = false;
                std::int64_t lead_from = std::max(
                    tick_now, next_on - early_ticks(static_cast<std::uint32_t>(t), *clip, jn, tick_frames));
                for (std::uint32_t i = 0; i < p.sounding_count && lead_from < next_on; ++i) {
                    const ClipVoice& v = p.sounding[i];
                    lead_from = std::max(lead_from, (v.loop_base + static_cast<std::int64_t>(v.start) + next_on + 1) / 2);
                    for (std::size_t k = jn; k < notes.size() && notes[k].start == notes[jn].start; ++k) {
                        if (notes[k].pitch == v.pitch) {
                            lead_from = std::max(lead_from, v.end);
                        }
                    }
                }
                p.early_tick = std::min(lead_from, next_on);
            }
            // Issue #417: BREATH ahead of the next note, once the rest before it has begun.
            if (p.sounding_count == 0 && p.breath_tick != next_on) {
                p.breath_tick = next_on;
                breathe_ahead(static_cast<std::uint32_t>(t), *clip, jn, next_on - tick_now, tick_frames, now,
                              next_on - p.early_tick);
            }
            // (Not while a launch or a stop waits: it may land first.)
            if (!p.early_fired && p.early_tick < next_on && !p.pending) {
                if (p.early_tick <= tick_now) {
                    // Its notes now, as the loop above would at next_on.
                    p.early_fired = true;
                    const std::int64_t base_on = next_on - static_cast<std::int64_t>(notes[jn].start);
                    for (std::size_t k = jn; k < notes.size() && notes[k].start == notes[jn].start; ++k) {
                        const ClipNote& n = notes[k];
                        for (std::uint32_t i = 0; i < p.sounding_count; ++i) {
                            if (p.sounding[i].pitch == n.pitch) { // never left hanging under a new one
                                clip_note_off(t, p, i, now);
                                break;
                            }
                        }
                        track_words_[t].words = {clip->text_id(), clip->note_syllable(k)};
                        track_words_[t].from_live = false;
                        clip_note_length(static_cast<std::uint32_t>(t),
                                         base_on + static_cast<std::int64_t>(n.end()) - tick_now, tick_frames);
                        track_note(static_cast<std::uint32_t>(t), n.pitch, static_cast<float>(n.velocity) / 127.0f,
                                   true, now);
                        pool_.note_length(0.0);
                        p.sounding[p.sounding_count++] =
                            ClipVoice{base_on + static_cast<std::int64_t>(n.end()), base_on, n.start, n.pitch,
                                      n.velocity};
                        post(Event::make_clip_note(ClipNoteEvent{p.clip, track, n.pitch, n.velocity, true}, now));
                        next_event = std::min(next_event, base_on + static_cast<std::int64_t>(n.end()));
                    }
                } else {
                    next_event = std::min(next_event, p.early_tick);
                }
            }
        }
    }

    if (changed) {
        count_players();
    }
    // Issue #258 (ADR 0303): once every clip has stopped (single clips
    // stopped one by one), SCENE modulators have no current scene. Not on a
    // scene launch's own frame: the launch sets it (an empty scene too).
    if (clip_stopped && !scene_fires && mod_scene_ != no_scene) {
        bool playing = false;
        for (const ClipPlayer& p : players_) {
            playing = playing || p.clip != no_clip;
        }
        if (!playing) {
            set_mod_scene(no_scene, now);
        }
    }
    if (next_event == std::numeric_limits<std::int64_t>::max() && !waiting) {
        return end;
    }
    std::int64_t frames_to = 0;
    if (at_beat) {
        frames_to = 1; // the next beat's length is known once its first frame is rendered
    } else if (next_event == std::numeric_limits<std::int64_t>::max()) {
        frames_to = g.frames_to_next_beat; // only a launch waiting: its next chance
    } else if (next_event <= (beat + 1) * tpb) {
        const std::int64_t q = next_event - beat * tpb;
        frames_to = (q * length + tpb - 1) / tpb - into; // >= 1: next_event > tick_now
    } else {
        frames_to = g.frames_to_next_beat;
    }
    frames_to = std::max<std::int64_t>(frames_to, 1);
    return frames_to < static_cast<std::int64_t>(end - pos) ? pos + static_cast<std::uint32_t>(frames_to) : end;
}

void Engine::post(const Event& event) noexcept
{
    if (!events_.try_push(event)) {
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace pun::engine
