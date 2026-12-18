// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/voice_pool.hpp>

#include "world_voices.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/pitch_cache.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

VoicePool::VoicePool(std::size_t voices, std::size_t fade_slots, std::size_t live_shifters,
                     const PitchShifterSettings& shifter, std::size_t zones)
    : sinc_table_(std::make_unique<const SincTable>()),
      sinc_(*sinc_table_),
      voices_(std::max<std::size_t>(voices, 1)),
      slots_(std::max<std::size_t>(voices, 1) + fade_slots),
      live_shifters_(live_shifters),
      shifter_settings_(shifter),
      zone_count_(std::clamp<std::size_t>(zones, 1, 255))
{
    zones_ = std::make_unique<Zone[]>(zone_count_);
    zone_touched_ = std::make_unique<bool[]>(zone_count_);
    single_out_ = std::make_unique<float*[]>(zone_count_ * 2);
    slots_array_ = std::make_unique<Voice[]>(slots_);
    b_array_ = std::make_unique<Voice[]>(slots_);
    finished_ = std::make_unique<std::int64_t[]>(voices_);
    shifter_states_ = std::make_unique<ShifterState[]>(std::max<std::size_t>(live_shifters_, 1));
    free_shifters_ = std::make_unique<ShifterState*[]>(std::max<std::size_t>(live_shifters_, 1));
    reserve_zone(0);
    filters_ = std::make_unique<VoiceFilter[]>(slots_);
    filter_stereo_ = std::make_unique<bool[]>(slots_);
    filter_envs_ = std::make_unique<FilterEnvelope[]>(slots_);
    fm_ = std::make_unique<FmVoice[]>(slots_);
    speech_grains_ = std::make_unique<SpeechGrains[]>(slots_ * 2);
    vocoders_ = std::make_unique<Vocoder[]>(slots_ * 2);
    world_ = std::make_unique<WorldVoices>(world_voices + world_reserve); // issue #420
    for (std::vector<float>& f : fade_in_) {
        f.assign(declick_frames_, 0.0f);
    }
    reset();
}

VoicePool::~VoicePool()
{
    for (std::size_t z = 0; z < zone_count_; ++z) {
        delete[] zones_[z].paths.load(std::memory_order_acquire);
    }
}

void VoicePool::reserve_zone(std::size_t zone)
{
    if (zone >= zone_count_ || zones_[zone].paths.load(std::memory_order_acquire) != nullptr) {
        return;
    }
    auto paths = std::make_unique<KeyPath[]>(128 * 2);
    KeyPath* expected = nullptr;
    if (zones_[zone].paths.compare_exchange_strong(expected, paths.get(), std::memory_order_acq_rel)) {
        paths.release(); // the zone owns them now
    }
}

void VoicePool::reset_zone(Zone& z) noexcept
{
    z.directions[0] = z.directions[1] = PlayDirection::forward;
    for (std::size_t l = 0; l < 2; ++l) {
        z.loops[l] = {};
        z.loop_sounds[l] = nullptr;
    }
    z.mix_target[0] = 1.0f;
    z.mix_target[1] = 0.0f;
    z.base_mix[0] = 1.0f;
    z.base_mix[1] = 0.0f;
    z.mod = nullptr;
    z.mod_count = 0;
    z.mod_b_offset = false;
    z.envelope_settings = AmpEnvelopeSettings{};
    z.envelope_times = AmpEnvelope::times(z.envelope_settings, sample_rate_);
    z.filter_settings = FilterSettings{};
    z.filter_targets = VoiceFilter::targets(z.filter_settings, sample_rate_);
    for (LayerTape& t : z.tapes) {
        t.clear();
    }
    if (KeyPath* paths = z.paths.load(std::memory_order_acquire); paths != nullptr) {
        for (std::size_t i = 0; i < 128 * 2; ++i) {
            paths[i].head = 0;
            paths[i].count = 0;
            paths[i].sound = nullptr;
        }
    }
    z.osc_semitones[0] = z.osc_semitones[1] = 0.0;
    z.base_osc[0] = z.base_osc[1] = 0.0;
    z.correct_ms[0] = z.correct_ms[1] = 0.0; // issue #351
    z.correct[0] = z.correct[1] = 1.0;
    z.last_sung[0] = z.last_sung[1] = std::numeric_limits<double>::quiet_NaN(); // issue #413
    z.breath.stop(); // issue #417
    z.last_key = no_key;
    z.fm_settings = FmSettings{};
    z.fm_targets = fm_targets(z.fm_settings, sample_rate_);
    z.pitch_env_settings = PitchEnvSettings{}; // issue #333
    z.pitch_env = pitch_env_targets(z.pitch_env_settings, sample_rate_);
    z.vari = Vari{}; // issue #296
    for (auto& counters : z.rr) { // issue #196
        std::fill(std::begin(counters), std::end(counters), 0u);
    }
    z.rr_keymap[0] = z.rr_keymap[1] = nullptr;
}

void VoicePool::reset_round_robin() noexcept
{
    for (std::size_t zi = 0; zi < zone_count_; ++zi) {
        for (auto& counters : zones_[zi].rr) {
            std::fill(std::begin(counters), std::end(counters), 0u);
        }
    }
}

void VoicePool::prepare(double sample_rate)
{
    if (sample_rate != shifter_rate_) {
        shifter_rate_ = 0.0;
        std::uint32_t start_frames = shifter_chunk;
        for (std::size_t i = 0; i < std::max<std::size_t>(live_shifters_, 1); ++i) {
            ShifterState& s = shifter_states_[i];
            s.mono.configure(1, sample_rate, shifter_settings_);
            s.stereo.configure(2, sample_rate, shifter_settings_);
            start_frames = std::max({start_frames, s.mono.start_frames(), s.stereo.start_frames(),
                                     s.mono.aligned_frames(), s.stereo.aligned_frames()}); // GLIDE: to_live
        }
        for (std::vector<float>& f : feed_) {
            f.assign(start_frames, 0.0f);
        }
        for (std::vector<float>& f : dry_) { // GLIDE: to_live
            f.assign(std::max(shifter_states_[0].mono.block_frames(), shifter_states_[0].stereo.block_frames()), 0.0f);
        }
        shifter_latency_ = shifter_states_[0].mono.output_latency();
        shifter_lead_ = shifter_states_[0].mono.start_frames() + shifter_latency_;
        shifter_rate_ = sample_rate;
    }
    sample_rate_ = sample_rate;
    declick_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(sample_rate * 0.001)));
    inv_declick_ = 1.0 / static_cast<double>(declick_frames_);
    for (std::vector<float>& f : fade_in_) {
        f.assign(declick_frames_, 0.0f);
    }
    turn_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(sample_rate * 0.005)));
    inv_turn_ = 1.0 / static_cast<double>(turn_frames_);
    land_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(sample_rate * 0.010))); // ADR 0334
    inv_land_ = 1.0 / static_cast<double>(land_frames_);
    // The balance glide (issue #17): a one-pole with a 5 ms time constant.
    mix_coeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.005 * sample_rate)));
    fm_coeff_ = 1.0 - std::exp(-1.0 / (0.005 * sample_rate)); // issue #170: the same glide
    bank_ = VocoderBank::make(sample_rate); // issue #352
    bright_eq_ = BrightEq::at(sample_rate, SpeechGrains::control_frames); // issue #417
    breath_filters_ = BreathFilters::at(sample_rate);
    vari_window_ = static_cast<std::uint32_t>(
        std::clamp<long>(std::lround(sample_rate * 0.020 / vari_step), 1, static_cast<long>(Vari::max_window))); // issue #296
    steals_ = 0;
    world_steals_ = 0; // issue #420
    world_fallbacks_ = 0;
    fade_cuts_ = 0;
    tape_ends_ = 0;
    reset();
}

void VoicePool::reset() noexcept
{
    for (std::size_t i = 0; i < slots_; ++i) {
        slots_array_[i] = Voice{};
        b_array_[i] = Voice{};
        b_array_[i].layer = 1;
        filters_[i].reset();
        filter_stereo_[i] = false;
        filter_envs_[i] = FilterEnvelope{};
        fm_[i] = FmVoice{};
    }
    world_->reset(); // issue #420: every WORLD voice free
    world_used_ = 0;
    world_fading_ = 0;
    // The stack pops from the back: shifter 0 is used first.
    free_count_ = live_shifters_;
    for (std::size_t i = 0; i < live_shifters_; ++i) {
        free_shifters_[i] = &shifter_states_[live_shifters_ - 1 - i];
    }
    active_ = 0;
    finished_count_ = 0;
    next_serial_ = 0;
    live_pending_ = 0; // GLIDE
    live_window_at_ = -1;
    live_moves_left_ = 0;
    for (std::size_t z = 0; z < zone_count_; ++z) {
        reset_zone(zones_[z]);
    }
    last_b_source_ = KeySource::none;
    last_b_note_ = 0;
}

void VoicePool::free_slot(Voice& v) noexcept
{
    v.envelope.reset();
    v.sample = nullptr;
    v.owner = nullptr;
    v.path = nullptr;
    v.fade_in_left = 0;
    v.source = KeySource::none;
    v.glide_len = 0;
    v.slice = false; // issue #183
    v.one_shot = false;
    v.landing = Landing::none; // issue #293
    v.land_source = KeySource::none;
    v.land_sample = nullptr;
    v.land_owner = nullptr;
    v.carrier = false; // issue #352
    v.xf_sample = nullptr;
    v.xf_owner = nullptr;
    if (v.live_pending) { // GLIDE: it won't move now
        v.live_pending = false;
        --live_pending_;
    }
    if (v.shifter != nullptr) {
        free_shifters_[free_count_++] = v.shifter;
        v.shifter = nullptr;
    }
    free_world(v); // issue #420
}

VoicePool::Pick VoicePool::pick(const SoundView& sound, const void* owner, const PitchSet* pitches,
                                std::uint8_t note, bool may_play_uncached, std::size_t free_shifters) const noexcept
{
    Pick p;
    p.note = note;
    if (sound.osc.on()) { // issue #168: an oscillator, at the note's own pitch
        p.source = KeySource::osc;
        p.owner = owner;
        p.wave = sound.osc.wave;
        p.free = sound.osc.free;
        p.shift = static_cast<double>(note) - 60.0;
        return p;
    }
    if (sound.speech != nullptr) { // issue #350
        const SpeechAudio* speech = sound.speech->find(words_.text);
        const auto words = static_cast<SpeechWords>(
            speech_words_moved(static_cast<int>(sound.speech->settings().words), speech_words_sum_)); // issue #423
        if (speech != nullptr && p.speech.start(*speech, words, words_.syllable, sample_rate_, speech_reverse_)) {
            p.source = KeySource::speech;
            p.owner = owner;
            p.sample = &speech->sample();
            p.channels = SoundChannels::left; // one signal
            p.shift = static_cast<double>(note) - 60.0; // the root: C3
            const SpeechMode mode = sound.speech->settings().mode;
            p.tuned = sings(mode);
            // Issue #420: WORLD where the analysis has landed (else TUNE).
            if (const SpeechWorld* w = mode == SpeechMode::world ? sound.speech->find_world(words_.text) : nullptr;
                w != nullptr && w->usable() &&
                p.world_reader.start(*speech, *w, words, words_.syllable, speech_reverse_)) {
                p.world = w;
            }
            // Issue #411: in output frames (the speech is read at its own speed).
            p.voiced_lead = static_cast<std::uint32_t>(
                std::lround(p.speech.unvoiced_lead() * sample_rate_ / speech->sample().sample_rate()));
        }
        return p; // not rendered yet, or nothing to say: silent
    }
    if (sound.sample == nullptr) {
        return p;
    }
    if (sound.slices != nullptr && sound.slices->slicing()) {
        return pick_slice(sound, owner, note); // issue #183
    }
    // Where the sound comes from (see the top of voice_pool.hpp), decided
    // before a voice is stolen for it.
    p.shift = static_cast<double>(note) - static_cast<double>(sound.root_key) + sound.fine_tune_cents / 100.0;
    p.sample = sound.sample;
    p.channels = sound.channels; // issue #294
    p.owner = owner;
    if (p.shift == 0.0) {
        p.source = KeySource::root;
    } else if (const Sample* key = sound.tempo_copy != nullptr ? sound.tempo_copy->key(note) : nullptr; key != nullptr) {
        p.source = KeySource::cached; // issue #339: kept by the snapshot, as the copy itself
        p.sample = key;
    } else if (pitches != nullptr && pitches->matches(sound) && pitches->current(note) != nullptr) {
        p.source = KeySource::cached;
        p.sample = pitches->current(note);
        p.owner = pitches;
    } else if (may_play_uncached && free_shifters > 0) {
        p.source = KeySource::live;
    } else if (pitches != nullptr && pitches->any(note) != nullptr) {
        p.source = KeySource::stale;
        p.sample = pitches->any(note);
        p.owner = pitches;
    } else {
        p.source = KeySource::not_cached;
        p.sample = nullptr;
        p.owner = nullptr;
    }
    return p;
}

SoundView VoicePool::tempo_view(const SamplerZone& zone, SoundSlot slot) const noexcept
{
    SoundView v = view_of(zone, slot);
    const bool a = slot == SoundSlot::a;
    const double own = a ? zone.shape_readout.tempo_bpm : zone.b.shape_readout.tempo_bpm;
    const TempoCopies* copies = a ? zone.tempo_copies.get() : zone.b.tempo_copies.get();
    if (v.sample == nullptr) {
        return v; // an oscillator, SPEECH, a keymap, or nothing yet
    }
    if (const TempoCopy* c = copy_for_tempo(copies, own, song_tempo_); c != nullptr) {
        v.sample = c->sample.get();
        v.shape_readout = &c->shape;
        v.root_key = c->root_key;
        v.fine_tune_cents = c->fine_tune_cents;
        v.tempo_copy = c;
    }
    return v;
}

VoicePool::Pick VoicePool::pick_at_tempo(const SamplerZone& zone, SoundSlot slot, SoundView& sound, const void* owner,
                                         const PitchSet* pitches, std::uint8_t note, bool may_play_uncached,
                                         std::size_t free_shifters) const noexcept
{
    const SoundView copy = tempo_view(zone, slot);
    if (copy.tempo_copy != nullptr) {
        const Pick p = pick(copy, owner, nullptr, note, may_play_uncached, free_shifters);
        // A key without its copy: the zone's own cache may have it.
        const bool own_better = p.source == KeySource::live && copy.sample == sound.sample;
        if (sounds(p.source) && !own_better) {
            sound = copy;
            return p;
        }
    }
    return pick(sound, owner, pitches, note, may_play_uncached, free_shifters);
}

void VoicePool::pair_up(Pick& a, Pick& b) noexcept
{
    for (Pick* p : {&a, &b}) {
        Pick& other = p == &a ? b : a;
        if (p->source != KeySource::speech || p->tuned || other.source == KeySource::speech) {
            continue;
        }
        p->unbalanced = true;
        if (sounds(other.source)) {
            p->carried = true;
            other.carrier = true;
            other.voiced_lead = p->voiced_lead; // issue #411
        }
    }
}

VoicePool::Pick VoicePool::pick_slice(const SoundView& sound, const void* owner, std::uint8_t key) noexcept
{
    Pick p;
    p.note = sound.root_key; // the sound's own pitch (FM's period)
    const SoundSlices& sl = *sound.slices;
    if (key < slice_base_key || static_cast<std::uint32_t>(key - slice_base_key) >= sl.count) {
        return p; // a key outside the slices: nothing
    }
    const std::size_t i = key - slice_base_key;
    // Source frames -> frames of the playable sound, as resolve_loop maps
    // the loop's points (loop.cpp; along the warp map for a warped sound,
    // issue #190), clamped to S..E, rounded to a frame.
    const double frames = static_cast<double>(sound.sample->frames());
    const ShapeReadout* r = sound.shape_readout;
    const bool mapped = sound.source != nullptr && r != nullptr && r->end > r->start && r->frames > 0;
    double lo = 0.0;
    double hi = frames;
    if (mapped) {
        lo = static_cast<double>(r->start);
        hi = static_cast<double>(r->end);
    }
    const auto map = [&](double source_frame) noexcept {
        const double f = std::clamp(source_frame, lo, hi);
        return std::clamp(std::round(mapped ? shaped_frame(*r, f) : f), 0.0, frames);
    };
    const double from = map(static_cast<double>(sl.starts[i]));
    const double to = i + 1 < sl.count ? map(static_cast<double>(sl.starts[i + 1])) : map(hi);
    if (!(to > from)) {
        return p; // a slice of no frames
    }
    p.source = KeySource::root;
    p.sample = sound.sample;
    p.channels = sound.channels; // issue #294
    p.owner = owner;
    p.shift = 0.0;
    p.slice = true;
    p.one_shot = sl.one_shot;
    p.choke = sl.choke;
    p.slice_from = from;
    p.slice_to = to;
    return p;
}

void VoicePool::choke(std::size_t zi, std::uint8_t layer) noexcept
{
    Voice* layers = layer == 0 ? slots_array_.get() : b_array_.get();
    for (std::size_t i = 0; i < voices_; ++i) {
        Voice& v = layers[i];
        if (v.slice && v.zone == zi && !v.envelope.idle()) {
            v.envelope.fade(declick_frames_); // ends as a stolen voice does; the slot ends with its last layer
            if (v.envelope.idle()) {
                free_slot(v);
                if (slot_idle(i)) {
                    --active_;
                }
            }
        }
    }
}

void VoicePool::fade_b(std::size_t zi) noexcept
{
    for (std::size_t i = 0; i < voices_; ++i) {
        Voice& v = b_array_[i];
        if (v.zone == zi && !v.envelope.idle()) {
            v.envelope.fade(declick_frames_); // as a stolen voice ends; the slot ends with its last layer
            if (v.envelope.idle()) {
                free_slot(v);
                if (slot_idle(i)) {
                    --active_;
                }
            }
        }
    }
}

KeySource VoicePool::note_on(std::size_t zi, const SamplerZone& zone, bool may_play_uncached, const void* owner,
                             const PitchSet* pitches, const PitchSet* pitches_b, std::uint8_t note, float velocity,
                             std::int64_t now, const SpeechNote& words) noexcept
{
    words_ = words;
    speech_reverse_ = false;
    speech_words_sum_ = 0.0f;
    last_b_source_ = KeySource::none;
    if (note > 127 || zi >= zone_count_) {
        return KeySource::none;
    }
    // Issue #423 (ADR 0434): WORDS and DIRECTION under modulation, as last
    // worked out (as the B offset), taken now; a sounding note keeps its own.
    // DIRECTION is each sound's own (issue #442): set before each pick().
    if (const Zone& zw = zones_[zi]; zw.mod != nullptr && zw.mod_count > 0) {
        speech_words_sum_ = zw.mod[zw.mod_count - 1].speech_words;
    }
    if (!(velocity > 0.0f)) {
        note_off(zi, note, now);
        return KeySource::none;
    }
    // Issue #417: BREATH from the note on, after a rest (unless one was
    // drawn ahead of it).
    float breath = breath_level(zone, words, velocity);
    if (breath > 0.0f &&
        (!rested(zi, now) || zones_[zi].breath.near(now, std::llround(SpeechBreath::rest_seconds * sample_rate_)))) {
        breath = 0.0f;
    }
    zones_[zi].last_key = now;
    if (has_keymap(zone)) {
        return note_on_keymap(zi, zone, may_play_uncached, owner, pitches, pitches_b, note, velocity, now); // issue #196
    }
    SoundView sound_a = view_of(zone, SoundSlot::a); // issue #339: or a copy for the tempo now
    SoundView sound_b = view_of(zone, SoundSlot::b);
    speech_reverse_ = speech_reverse_of(zi, zone, SoundSlot::a); // issue #408: SPEECH FWD / REV; P-P reads FWD
    Pick a = pick_at_tempo(zone, SoundSlot::a, sound_a, owner, pitches, note, may_play_uncached, free_count_);
    speech_reverse_ = speech_reverse_of(zi, zone, SoundSlot::b); // issue #442: B's own
    // B at the key + its offset (ADR 0028), from its own root (ADR 0029).
    // A takes a live shifter first; B gets one if another is free.
    Pick b;
    // Issue #114: a modulated offset, as last worked out.
    const Zone& zm = zones_[zi];
    const int offset = zm.mod_b_offset ? zm.mod[zm.mod_count - 1].b_offset
                                       : std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset,
                                                    SamplerZone::max_b_offset);
    // Issue #183: B in SLICES maps from the key itself.
    const bool b_slices =
        !sound_b.osc.on() && sound_b.speech == nullptr && sound_b.slices != nullptr && sound_b.slices->slicing();
    const int b_note = b_slices ? static_cast<int>(note) : static_cast<int>(note) + offset;
    if (has_sound(sound_b) && b_note >= 0 && b_note <= 127) {
        b = pick_at_tempo(zone, SoundSlot::b, sound_b, owner, pitches_b, static_cast<std::uint8_t>(b_note),
                          may_play_uncached, free_count_ - (a.source == KeySource::live ? 1u : 0u));
    }
    last_b_source_ = b.source;
    last_b_note_ = static_cast<std::uint8_t>(std::clamp(b_note, 0, 127));
    if (!sounds(a.source) && !sounds(b.source)) {
        return a.source;
    }
    // Tape length (issue #23), a tape per sound (issue #443): the key goes
    // down on each sound's tape with what it has left there. Slices and
    // SPEECH ignore the tape (issues #183, #350): a layer out of its tape
    // doesn't sound, the others do; out of tape everywhere, nothing does.
    Zone& z = zones_[zi];
    const KeySource a_source = a.source;
    std::int64_t tape[2] = {-1, -1};
    double tape_time[2] = {0.0, 0.0};
    bool resume[2] = {false, false};
    Pick* const layer_picks[2] = {&a, &b};
    for (std::size_t l = 0; l < 2; ++l) {
        const TapeLength& settings = tape_of(zone, l == 0 ? SoundSlot::a : SoundSlot::b);
        LayerTape& lt = z.tapes[l];
        KeyTape& key = lt.keys[note];
        if (!settings.on) {
            lt.length = 0.0;
            key = KeyTape{};
            continue;
        }
        // Tape mode RESUME (issue #26): the key's tape used is where its path
        // is. A zone without paths (reserve_zone) plays RESUME as RESTART.
        resume[l] = settings.mode == TapeMode::resume && key_path(zi, note, l) != nullptr;
        const double length = std::clamp(settings.length_seconds, 0.0, TapeLength::max_length_seconds);
        const double rewind = std::clamp(settings.rewind_seconds, 0.0, TapeLength::max_rewind_seconds);
        lt.length = std::round(length * sample_rate_);
        lt.rewind_per_frame = rewind > 0.0 ? length / rewind : 0.0;
        const double used = tape_used(lt, key, now);
        key.used = used;
        key.since = now;
        key.down = true;
        tape[l] = static_cast<std::int64_t>(std::floor(lt.length - used));
        tape_time[l] = used;
        if (Pick& p = *layer_picks[l]; tape[l] <= 0 && sounds(p.source) && !p.off_tape()) {
            p = Pick{}; // no tape left in this sound: the layer is not sounded
        }
    }
    if (!sounds(a.source) && !sounds(b.source)) {
        return a_source; // no tape left: not sounded
    }
    pair_up(a, b); // issue #352
    for (std::size_t l = 0; l < 2; ++l) {
        if (resume[l]) {
            // The key's path is now this note's: a voice still held on it
            // stops recording (it plays on).
            Voice* layers = l == 0 ? slots_array_.get() : b_array_.get();
            for (std::size_t i = 0; i < slots_; ++i) {
                if (layers[i].note == note && layers[i].zone == zi) {
                    layers[i].path = nullptr;
                }
            }
        } else if (KeyPath* path = key_path(zi, note, l); path != nullptr) { // RESTART or no tape: no path
            path->count = 0;
        }
    }

    // CHOKE (issue #183): a new slice of a sound cuts the ones playing.
    if (a.slice && a.choke) {
        choke(zi, 0);
    }
    if (b.slice && b.choke) {
        choke(zi, 1);
    }

    const std::size_t slot = take_slot();

    z.directions[0] = zone.direction; // the sounds' directions (issue #442), the loop, balance, envelope and filter
    z.directions[1] = zone.b_direction;
    set_loop(zi, sound_a, sound_b);
    set_balance(zi, zone);
    set_envelope(zi, zone);
    set_filter(zi, zone);
    set_osc(zi, zone);
    set_speech(zi, zone); // issue #351
    set_fm(zi, zone);
    set_pitch_env(zi, zone); // issue #333
    // RESUME: where each layer's path is at its key's tape time. The path
    // goes on from there whether the layer sounds or not.
    KeyPath* paths[2] = {nullptr, nullptr};
    PathSegment at[2];
    bool resumed[2] = {false, false};
    for (std::size_t l = 0; l < 2; ++l) {
        if (!resume[l]) {
            continue;
        }
        KeyPath& path = *key_path(zi, note, l);
        if (z.loop_sounds[l] == nullptr || (l == 0 ? a.off_tape() : b.off_tape())) { // a slice has no path (issue #183)
            path.count = 0;
            continue;
        }
        if (tape_time[l] > 0.0 && path.count > 0 && path.sound == z.loop_sounds[l]) {
            at[l] = path_at(path, tape_time[l]);
            truncate(path, tape_time[l]);
            push_segment(path, at[l]);
            resumed[l] = true;
        } else { // from the start: a fresh path
            path.head = 0;
            path.count = 0;
            path.sound = z.loop_sounds[l];
        }
        paths[l] = &path;
    }
    const std::uint64_t serial = next_serial_++;
    if (sounds(a.source)) { // a slice: no tape (issue #183)
        start_layer(slots_array_[slot], a, zone, zi, 0, note, velocity, now, a.off_tape() ? -1 : tape[0], paths[0],
                    resumed[0] ? &at[0] : nullptr, tape_time[0]);
    }
    if (sounds(b.source)) {
        start_layer(b_array_[slot], b, zone, zi, 1, note, velocity, now, b.off_tape() ? -1 : tape[1], paths[1],
                    resumed[1] ? &at[1] : nullptr, tape_time[1]);
    }
    slots_array_[slot].serial = serial;
    b_array_[slot].serial = serial;
    slots_array_[slot].zone = static_cast<std::uint8_t>(zi); // both layers: the slot's filter follows the zone
    b_array_[slot].zone = static_cast<std::uint8_t>(zi);
    // The note's filter envelope (ADR 0174) and filter (issue #24), from
    // silence at the zone's settings.
    start_filter_envelope(slot, z.filter_targets, std::clamp(velocity, 0.0f, 1.0f));
    filters_[slot].start(z.filter_targets, filter_level(slot), filter_note(slot, z.filter_targets));
    start_fm(slot, z.fm_targets, std::clamp(velocity, 0.0f, 1.0f)); // its FM (issue #170)
    // An oscillator is mono (issue #168).
    filter_stereo_[slot] =
        (sounds(a.source) && !a.carrier && a.sample != nullptr && reads_stereo(*a.sample, a.channels)) ||
        (sounds(b.source) && !b.carrier && b.sample != nullptr && reads_stereo(*b.sample, b.channels));
    slots_array_[slot].fresh = true; // issue #114: a modulated zone starts it again at its sub-block's values
    if (slot_idle(slot)) { // e.g. attack 0, decay 0, sustain 0: nothing to play
        return a.source;
    }
    ++active_;
    if (breath > 0.0f) { // issue #417
        z.breath.start(now,
                       static_cast<std::uint32_t>(std::lround(SpeechBreath::at_note_seconds * sample_rate_)), breath,
                       breath_seed(zi, now));
    }
    return a.source;
}

float VoicePool::breath_level(const SamplerZone& zone, const SpeechNote& words, float velocity) noexcept
{
    float level = 0.0f;
    for (const SoundSlot slot : {SoundSlot::a, SoundSlot::b}) {
        const SpeechSound* sound = speech_of(zone, slot);
        const SpeechControls& c = slot == SoundSlot::a ? zone.speech_controls : zone.b.speech_controls;
        if (sound == nullptr || !sings(sound->settings().mode) || !(c.breath > 0.0)) {
            continue;
        }
        const SpeechAudio* speech = sound->find(words.text);
        if (speech == nullptr) {
            continue;
        }
        const double l = std::min(c.breath, 1.0) * SpeechBreath::under_vowels * static_cast<double>(speech->vowel_level()) *
                         std::clamp(static_cast<double>(velocity), 0.0, 1.0);
        level = std::max(level, static_cast<float>(l));
    }
    return level;
}

bool VoicePool::rested(std::size_t zi, std::int64_t now) const noexcept
{
    const Zone& z = zones_[zi];
    if (z.last_key != no_key && now - z.last_key < std::llround(SpeechBreath::rest_seconds * sample_rate_)) {
        return false;
    }
    for (std::size_t i = 0; i < voices_; ++i) {
        for (const Voice* layers : {slots_array_.get(), b_array_.get()}) {
            const Voice& v = layers[i];
            if (v.zone == zi && !v.envelope.idle() && v.envelope.held() && !v.carrier && !v.one_shot &&
                !(v.source == KeySource::speech && speech_leaving(v))) {
                return false;
            }
        }
    }
    return true;
}

std::uint64_t VoicePool::breath_seed(std::size_t zi, std::int64_t at) noexcept
{
    return (static_cast<std::uint64_t>(zi) + 1) * 0x9E3779B97F4A7C15ull ^ static_cast<std::uint64_t>(at);
}

void VoicePool::breathe_before(std::size_t zi, const SamplerZone& zone, const SpeechNote& words, float velocity,
                               std::int64_t note_at, double rest_frames, std::int64_t now) noexcept
{
    const double rate = sample_rate_;
    if (zi >= zone_count_ || !(rest_frames >= SpeechBreath::rest_seconds * rate - 0.5)) {
        return;
    }
    const float level = breath_level(zone, words, velocity);
    if (!(level > 0.0f)) {
        return;
    }
    double length = std::min(SpeechBreath::longest_seconds * rate, rest_frames - SpeechBreath::room_seconds * rate);
    double start = static_cast<double>(note_at) - SpeechBreath::before_seconds * rate - length;
    if (start < static_cast<double>(now)) { // late: what is left of it
        length -= static_cast<double>(now) - start;
        start = static_cast<double>(now);
    }
    if (length < SpeechBreath::shortest_seconds * rate) {
        return;
    }
    const auto at = static_cast<std::int64_t>(std::llround(start));
    zones_[zi].breath.start(at, static_cast<std::uint32_t>(std::lround(length)), level, breath_seed(zi, at));
}

bool VoicePool::speech_reverse_of(std::size_t zi, const SamplerZone& zone, SoundSlot slot) const noexcept
{
    // Issue #408: SPEECH FWD / REV, P-P reads FWD; per sound (issue #442),
    // moved by the modulation on DIRECTION as last worked out (issue #423).
    const bool reverse = direction_of(zone, slot) == PlayDirection::reverse;
    if (const Zone& zw = zones_[zi]; zw.mod != nullptr && zw.mod_count > 0) {
        return speech_reverse_moved(reverse, zw.mod[zw.mod_count - 1].speech_direction);
    }
    return reverse;
}

double VoicePool::speech_lead(std::size_t zi, const SamplerZone& zone, const SpeechNote& words) const noexcept
{
    if (zi >= zone_count_ || has_keymap(zone)) {
        return 0.0;
    }
    // WORDS and DIRECTION as note_on would take them now (issue #423); the
    // direction each sound's own (issue #442).
    float words_sum = 0.0f;
    if (const Zone& zw = zones_[zi]; zw.mod != nullptr && zw.mod_count > 0) {
        words_sum = zw.mod[zw.mod_count - 1].speech_words;
    }
    double lead = 0.0;
    for (const SoundSlot slot : {SoundSlot::a, SoundSlot::b}) {
        if (!has_sound(zone, slot)) {
            continue;
        }
        const SpeechSound* sound = speech_of(zone, slot);
        if (sound == nullptr || !sings(sound->settings().mode)) {
            return 0.0; // it would start early too
        }
        const SpeechControls& c = slot == SoundSlot::a ? zone.speech_controls : zone.b.speech_controls;
        const SpeechAudio* speech = sound->find(words.text);
        if (!(c.early > 0.0) || speech == nullptr) {
            continue;
        }
        SpeechReader reader;
        const auto said =
            static_cast<SpeechWords>(speech_words_moved(static_cast<int>(sound->settings().words), words_sum));
        if (!reader.start(*speech, said, words.syllable, sample_rate_, speech_reverse_of(zi, zone, slot))) {
            continue;
        }
        const double onset = std::min(reader.unvoiced_lead() * sample_rate_ / speech->sample().sample_rate(),
                                      SpeechControls::max_early_seconds * sample_rate_);
        lead = std::max(lead, std::min(c.early, 1.0) * onset);
    }
    return lead;
}

std::size_t VoicePool::take_slot() noexcept
{
    // A free slot, one whose filter is not ringing out first (issue #24).
    std::size_t slot = voices_;
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slot_idle(i) && (slot == voices_ || filters_[slot].tail_left() > 0)) {
            slot = i;
            if (filters_[i].tail_left() == 0) {
                break;
            }
        }
    }
    if (slot == voices_) {
        slot = choose_victim();
        // The whole pair is stolen: both layers fade out in one fade slot.
        const std::size_t fade = slots_ > voices_ ? free_fade_slot() : slots_;
        if (fade < slots_) { // its filter goes with it (issue #24)
            filters_[fade] = filters_[slot];
            filter_stereo_[fade] = filter_stereo_[slot];
            filter_envs_[fade] = filter_envs_[slot];
            fm_[fade] = fm_[slot]; // and its FM (issue #170)
        }
        for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
            Voice& victim = layers[slot];
            if (fade < slots_) {
                Voice& fading = layers[fade];
                free_slot(fading); // a fade slot that was cut gives back its shifter
                fading = victim;   // takes the victim's shifter and its pending output with it
                if (victim.source == KeySource::speech) { // and its grains or its vocoder (issues #351, #352)
                    if (victim.tuned) {
                        grains_of(fading) = grains_of(victim);
                    } else {
                        vocoder_of(fading) = vocoder_of(victim);
                    }
                }
                victim.shifter = nullptr;
                victim.world = no_world; // its WORLD voice goes with it (issue #420)
                fading.live_pending = false; // GLIDE: it fades out as it is (the victim's free_slot counts it)
                fading.tape_fade = 0; // it fades out anyway
                fading.path = nullptr;
                fading.fresh = false; // it fades out as it is (issue #114)
                if (!fading.envelope.idle()) {
                    fading.envelope.fade(declick_frames_);
                }
                if (fading.envelope.idle()) {
                    free_slot(fading);
                }
            }
            free_slot(victim);
        }
        --active_;
        ++steals_;
    }
    return slot;
}

std::size_t VoicePool::pick_keymap(std::size_t zi, std::uint8_t layer, const Keymap& km, const void* owner,
                                   const PitchSet* pitches, std::uint8_t note, std::uint8_t velocity,
                                   bool may_play_uncached, std::size_t& shifters, Pick* picks,
                                   KeySource& aggregate) noexcept
{
    Zone& z = zones_[zi];
    std::uint32_t* rr = z.rr[layer];
    if (z.rr_keymap[layer] != &km) { // another keymap: its groups start at their first zone
        std::fill_n(rr, Keymap::max_zones + 1, 0u);
        z.rr_keymap[layer] = &km;
    }
    const std::span<const std::uint16_t> cell = km.cell(note, velocity);
    const std::size_t groups = km.group_count();
    // Round robin: of each group's zones holding the note, the one at the
    // group's counter (mod their count) plays; each group that held it moves on.
    std::uint16_t members[Keymap::max_zones + 1];
    std::uint16_t seen[Keymap::max_zones + 1];
    std::fill_n(members, groups + 1, std::uint16_t{0});
    std::fill_n(seen, groups + 1, std::uint16_t{0});
    for (const std::uint16_t k : cell) {
        ++members[km.group_index(k)];
    }
    const std::span<const KeymapZone> zones = km.zones();
    std::size_t n = 0;
    bool uncached = false;
    bool live = false;
    for (const std::uint16_t k : cell) {
        const std::uint16_t g = km.group_index(k);
        if (g != 0) {
            const bool turn = seen[g] == rr[g] % members[g];
            ++seen[g];
            if (!turn) {
                continue;
            }
        }
        if (n == Keymap::max_note_zones) {
            continue;
        }
        Pick p;
        if (zones[k].varispeed) {
            // Issue #261 (ADR 0307): the zone's sample at the pitch ratio, like
            // tape: no copy, no shifter.
            p.source = KeySource::root;
            p.sample = km.playable(k);
            p.owner = owner;
            p.note = note;
            p.shift = static_cast<double>(note) - static_cast<double>(zones[k].root_key) +
                      zones[k].fine_tune_cents / 100.0;
            p.varispeed = true;
            p.rate_scale = std::exp2(p.shift / 12.0);
        } else {
            SoundView view;
            view.sample = km.playable(k);
            view.root_key = zones[k].root_key;
            view.fine_tune_cents = zones[k].fine_tune_cents;
            p = pick(view, owner, pitches != nullptr ? pitches->zone(&km, k) : nullptr, note, may_play_uncached,
                     shifters);
        }
        if (p.source == KeySource::cached || p.source == KeySource::stale) {
            p.owner = pitches; // the sound's set holds the zone's copies
        }
        if (p.source == KeySource::live) {
            --shifters;
            live = true;
        }
        if (p.source == KeySource::not_cached) {
            uncached = true;
            continue;
        }
        if (!sounds(p.source)) {
            continue;
        }
        p.own_loop = true;
        p.loop = km.loop(k);
        p.loop_sound = km.playable(k);
        const KeymapGains gains = km.gains(k);
        p.out_l = gains.left;
        p.out_r = gains.right;
        p.keymap_zone = static_cast<std::int16_t>(k);
        picks[n++] = p;
    }
    for (std::size_t g = 1; g <= groups; ++g) {
        if (members[g] > 0) {
            ++rr[g];
        }
    }
    aggregate = uncached ? KeySource::not_cached : live ? KeySource::live : n > 0 ? picks[0].source : KeySource::none;
    return n;
}

KeySource VoicePool::note_on_keymap(std::size_t zi, const SamplerZone& zone, bool may_play_uncached, const void* owner,
                                    const PitchSet* pitches, const PitchSet* pitches_b, std::uint8_t note,
                                    float velocity, std::int64_t now) noexcept
{
    SoundView views[2] = {view_of(zone, SoundSlot::a), view_of(zone, SoundSlot::b)};
    const PitchSet* sets[2] = {pitches, pitches_b};
    const Zone& zm = zones_[zi];
    const int offset = zm.mod_b_offset ? zm.mod[zm.mod_count - 1].b_offset
                                       : std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset,
                                                    SamplerZone::max_b_offset);
    // As note_on: B in SLICES maps from the key itself, else at key + offset.
    const bool b_slices = views[1].keymap == nullptr && !views[1].osc.on() && views[1].speech == nullptr && views[1].slices != nullptr &&
                          views[1].slices->slicing();
    const int notes[2] = {static_cast<int>(note), b_slices ? static_cast<int>(note) : static_cast<int>(note) + offset};
    const std::uint8_t vel = keymap_velocity(velocity);
    Pick picks[2][Keymap::max_note_zones];
    std::size_t counts[2] = {0, 0};
    KeySource aggregate[2] = {KeySource::none, KeySource::none};
    std::size_t shifters = free_count_; // A takes live shifters first, as note_on
    for (std::uint8_t l = 0; l < 2; ++l) {
        SoundView& s = views[l];
        if (!has_sound(s) || notes[l] < 0 || notes[l] > 127) {
            continue;
        }
        const auto n = static_cast<std::uint8_t>(notes[l]);
        if (s.keymap != nullptr) {
            counts[l] = pick_keymap(zi, l, *s.keymap, owner, sets[l], n, vel, may_play_uncached, shifters, picks[l],
                                    aggregate[l]);
            continue;
        }
        Pick p = pick_at_tempo(zone, l == 0 ? SoundSlot::a : SoundSlot::b, s, owner, sets[l], n, may_play_uncached,
                               shifters);
        aggregate[l] = p.source;
        if (p.source == KeySource::live) {
            --shifters;
        }
        if (sounds(p.source)) {
            picks[l][0] = p;
            counts[l] = 1;
        }
    }
    last_b_source_ = aggregate[1];
    last_b_note_ = static_cast<std::uint8_t>(std::clamp(notes[1], 0, 127));
    std::size_t count = std::max(counts[0], counts[1]);
    if (count > 0) { // issue #352: in ROBOT the keymap's first layer is the carrier
        pair_up(picks[0][0], picks[1][0]);
        if (picks[0][0].carried || picks[1][0].carried) {
            count = 1;
        }
    }
    if (count == 0) {
        return aggregate[0];
    }
    // The tape is off in a zone with a keymap sound: no tape (either
    // sound's), no RESUME path.
    Zone& z = zones_[zi];
    for (std::size_t l = 0; l < 2; ++l) {
        z.tapes[l].length = 0.0;
        z.tapes[l].keys[note] = KeyTape{};
        if (KeyPath* path = key_path(zi, note, l); path != nullptr) {
            path->count = 0;
        }
    }
    // CHOKE (issue #183): the other sound may be a sample in SLICES.
    for (std::uint8_t l = 0; l < 2; ++l) {
        if (counts[l] > 0 && picks[l][0].slice && picks[l][0].choke) {
            choke(zi, l);
        }
    }
    z.directions[0] = zone.direction; // the sounds' directions (issue #442), the loop, balance, envelope and filter
    z.directions[1] = zone.b_direction;
    set_loop(zi, views[0], views[1]);
    set_balance(zi, zone);
    set_envelope(zi, zone);
    set_filter(zi, zone);
    set_osc(zi, zone);
    set_speech(zi, zone); // issue #351
    set_fm(zi, zone);
    set_pitch_env(zi, zone); // issue #333
    const float level = std::clamp(velocity, 0.0f, 1.0f);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t slot = take_slot();
        bool stereo = false;
        for (std::uint8_t l = 0; l < 2; ++l) {
            if (i >= counts[l]) {
                continue;
            }
            const Pick& p = picks[l][i];
            Voice& v = l == 0 ? slots_array_[slot] : b_array_[slot];
            (void)start_layer(v, p, zone, zi, l, note, velocity, now, -1, nullptr, nullptr, 0.0);
            // A panned or stereo layer: the slot's filter runs in stereo.
            stereo = stereo || (!p.carrier && ((p.sample != nullptr && reads_stereo(*p.sample, p.channels)) ||
                                               p.out_l != p.out_r));
        }
        const std::uint64_t serial = next_serial_++;
        slots_array_[slot].serial = serial;
        b_array_[slot].serial = serial;
        slots_array_[slot].zone = static_cast<std::uint8_t>(zi);
        b_array_[slot].zone = static_cast<std::uint8_t>(zi);
        start_filter_envelope(slot, z.filter_targets, level);
        filters_[slot].start(z.filter_targets, filter_level(slot), filter_note(slot, z.filter_targets));
        start_fm(slot, z.fm_targets, level);
        filter_stereo_[slot] = stereo;
        slots_array_[slot].fresh = true;
        if (!slot_idle(slot)) {
            ++active_;
        }
    }
    return aggregate[0];
}

bool VoicePool::start_layer(Voice& v, const Pick& p, const SamplerZone& zone, std::size_t zi, std::uint8_t layer, std::uint8_t key,
                            float velocity, std::int64_t now, std::int64_t tape, KeyPath* path, const PathSegment* at,
                            double tape_time) noexcept
{
    const Zone& z = zones_[zi];
    if (p.carrier) { // issue #352: as it would play alone, then at full level until its speech ends
        Pick alone = p;
        alone.carrier = false;
        const bool started = start_layer(v, alone, zone, zi, layer, key, velocity, now, tape, path, at, tape_time);
        if (started && !v.envelope.idle()) {
            v.carrier = true;
            v.unbalanced = true;
            v.velocity = 1.0f;
            v.envelope.start(AmpEnvelopeTimes{});
            if (v.source == KeySource::osc && speech_slide_[layer] > 0) { // GLIDE, from legato()
                start_glide(v, speech_from_[layer] - v.shift, speech_slide_[layer]);
                wait_for_voice(v, p.voiced_lead); // issue #411
            }
        }
        return started;
    }
    v.unbalanced = false;
    v.carried = false;
    if (p.source == KeySource::osc) {
        // Issue #168: an oscillator at the note's pitch. No direction, loop or
        // RESUME path; the tape, envelopes, balance and filter as a sample's.
        v = Voice{};
        v.layer = layer;
        v.zone = static_cast<std::uint8_t>(zi);
        v.owner = p.owner;
        v.shift = p.shift;
        v.source = KeySource::osc;
        v.mix = z.mix_target[layer];
        v.velocity = std::min(velocity, 1.0f);
        v.note = key;
        v.wave = p.wave;
        v.osc_note = static_cast<double>(p.note);
        v.vari = z.vari.now; // issue #296
        start_pitch_env(v, z, now); // issue #333
        const double step = osc_frequency(v.osc_note + z.osc_semitones[layer]) / sample_rate_ * v.vari;
        v.osc_step = std::min(step, osc_max_step);
        // Phase 0, or FREE: where an oscillator at this pitch running since
        // engine time 0 is now (frequency x time).
        const double phase = p.free ? std::fmod(v.osc_step * static_cast<double>(now), 1.0) : 0.0;
        v.osc.start(v.wave, phase, osc_seed(zi, layer, key, now), v.osc_step);
        v.fm_scale = 1.0 / (2.0 * std::numbers::pi); // FM (issue #170): radians to cycles
        v.fm_last = 0.0f;
        v.start_time = now;
        v.tape_end = tape;
        v.tape_fade = tape < 0 ? 0u : static_cast<std::uint32_t>(std::min<std::int64_t>(tape, declick_frames_));
        v.envelope.start(z.envelope_times);
        if (v.envelope.idle()) {
            free_slot(v);
        }
        return true;
    }
    if (p.source == KeySource::speech) {
        // Issue #350: the speech at the note's speed. No loop, RESUME path
        // or tape; the rest as a sample's. Its direction (issue #408) was
        // taken in pick(): the reader reads the reversed speech.
        free_world(v); // issue #420: never left behind
        v = Voice{};
        v.layer = layer;
        v.zone = static_cast<std::uint8_t>(zi);
        v.owner = p.owner;
        v.sample = p.sample;
        v.channels = p.channels;
        v.shift = p.shift;
        v.source = KeySource::speech;
        v.speech = p.speech;
        v.tuned = p.tuned;
        v.carried = p.carried;
        v.unbalanced = p.unbalanced;
        if (speech_slide_[layer] > 0) { // issue #351: GLIDE, from legato()
            start_glide(v, speech_from_[layer] - v.shift, speech_slide_[layer]);
            wait_for_voice(v, p.voiced_lead); // issue #411
        }
        v.position = v.speech.shown_position();
        v.mix = v.unbalanced ? 1.0f : z.mix_target[layer];
        v.velocity = std::min(velocity, 1.0f);
        v.note = key;
        v.unit_rate = p.sample->sample_rate() / sample_rate_; // its own speed, always
        v.rate = v.unit_rate;
        v.vari = z.vari.now;
        start_pitch_env(v, z, now);
        if (v.tuned) {
            grains_of(v) = SpeechGrains{}; // fm_scale: with the note sung (render_tuned)
            // Issue #413: SCOOP from the last note started here (a GLIDE's
            // slide takes its place); the first a little from below.
            double& last = zones_[zi].last_sung[layer];
            const double from = v.glide_len > 0 ? 0.0 : std::isnan(last) ? SpeechMovement::first_scoop : last - v.shift;
            last = v.shift;
            grains_of(v).movement.start(osc_seed(zi, layer, key, now), from, z.speech[layer]);
            // Issue #415: a note of known length ends its closing consonants with it.
            if (note_frames_ > 0.0) {
                const double close_at = v.speech.end_with(note_frames_, v.unit_rate, sample_rate_);
                v.close_at = close_at >= 0.0 ? static_cast<std::int64_t>(std::llround(close_at)) : -1;
            }
            if (p.world != nullptr) { // issue #420: a WORLD voice, if one is left (else TUNE)
                v.world = take_world();
            }
            if (v.world != no_world) {
                WorldVoices::One& w = *world_->voices[v.world];
                w.reader = p.world_reader;
                w.voice.start(&p.world->data(), osc_seed(zi, layer, key, now));
                w.base = 0;
                w.made = 0;
                w.read = WorldVoices::One::chunk; // the voice's lead: on time
                w.end = -1;
                w.hz = 0.0;
                w.hz_to = 0.0;
                w.own = 0.0;
                w.corrected = 0.0;
                w.fading = false;
                v.position = w.reader.place();
                // Issue #415 in WORLD: the closing consonants end with the
                // note, timed by the WORLD reader (its vowel's sounding part);
                // the plain reader (BLEND) closes with it.
                if (note_frames_ > 0.0) {
                    const double close_at = w.reader.end_with(note_frames_ / sample_rate_) * sample_rate_;
                    v.close_at = close_at >= 0.0 ? static_cast<std::int64_t>(std::llround(close_at)) : -1;
                }
            }
        } else { // issue #352: its vocoder, and the saw
            vocoder_of(v) = Vocoder{};
            v.fm_scale = 1.0 / (2.0 * std::numbers::pi);
            const double hz = osc_frequency(60.0 + v.shift + glide_offset(v, 0) + z.osc_semitones[layer]) * v.vari;
            v.osc_step = std::min(hz / sample_rate_, osc_max_step);
            v.osc.start(OscWave::saw, 0.0, 0, v.osc_step);
        }
        v.start_time = now;
        v.envelope.start(z.envelope_times);
        if (v.envelope.idle()) {
            free_slot(v);
        }
        return true;
    }
    const Sample* sample = p.sample;
    const LoopPoints& loop = p.own_loop ? p.loop : z.loops[layer]; // issue #196: a keymap zone's own
    const LoopPoints voice_loop = p.source == KeySource::stale ? clamp_loop(loop, sample->frames()) : loop;
    // RESUME (issue #26): from where the key's path is, heading its way in
    // P-P (FWD / REV: the zone's way). Outside the sound: not started.
    const PlayDirection direction = direction_of(zone, layer == 0 ? SoundSlot::a : SoundSlot::b); // issue #442: its own
    bool reverse = direction == PlayDirection::reverse;
    if (at != nullptr) {
        if (direction == PlayDirection::ping_pong && voice_loop.on) {
            reverse = at->rate < 0.0;
        }
        if (!(at->position > -1.0 && at->position < static_cast<double>(sample->frames()))) {
            return false;
        }
    }
    v.layer = layer;
    v.zone = static_cast<std::uint8_t>(zi);
    v.sample = sample;
    v.owner = p.owner;
    v.shift = p.shift;
    v.source = p.source;
    v.mix = z.mix_target[layer]; // starts at the balance as it is
    // Every source but live reads its sample (the zone's, or a copy at the
    // same rate) at the sample's own rate: issue #4's voice at 2^0.
    // Reverse (issue #16): the same rate, negative, from the last frame.
    // VARISPEED (issue #261): times the pitch ratio.
    const double rate = sample->sample_rate() / sample_rate_ * p.rate_scale;
    v.varispeed = p.varispeed;
    v.channels = p.channels; // issue #294: CHANNELS, at the note on
    v.base_rate = rate;
    v.unit_rate = rate;
    v.vari = z.vari.now; // issue #296: the zone's VARI as it is
    start_pitch_env(v, z, now); // issue #333: times the pitch envelope's ratio
    v.rate = (reverse ? -rate : rate) * v.vari;
    v.feed_rate = v.rate;
    v.inv_abs_rate = 1.0 / std::fabs(v.rate);
    v.position = at != nullptr ? at->position : reverse ? static_cast<double>(sample->frames() - 1) : 0.0;
    v.turn_left = 0;
    v.turn_looped = false;
    // The loop (issue #22): the sound's, resolved onto it. A stale copy (an
    // older sound) keeps it, clamped to its length.
    v.loop_sound = p.own_loop ? p.loop_sound : p.source == KeySource::stale ? nullptr : z.loop_sounds[layer];
    v.loop = voice_loop;
    // Keymaps (issue #196): the zone's gains (1 / 1 for every other layer).
    v.out_l = p.out_l;
    v.out_r = p.out_r;
    v.keymap_zone = p.keymap_zone;
    // Slices (issue #183): the read held to the slice, no loop.
    v.slice = p.slice;
    v.one_shot = p.slice && p.one_shot;
    v.read_lo = -1.0;
    v.read_end = static_cast<double>(sample->frames());
    if (p.slice) {
        v.read_lo = p.slice_from - 1.0;
        v.read_end = p.slice_to;
        v.position = reverse ? p.slice_to - 1.0 : p.slice_from;
        v.loop_sound = nullptr;
        v.loop = LoopPoints{};
    }
    v.velocity = std::min(velocity, 1.0f);
    v.note = key; // the key (note_off, tape); the layer plays p.note
    v.resampler = zone.resampler;
    v.linear.reset();
    // FM (issue #170): one period of the note / 2 pi, in frames of what the
    // voice reads (the sample or copy; a live voice: its shifter's output).
    // VARISPEED (issue #261): a period of the sample's own pitch (the note / the ratio).
    v.fm_scale = (p.source == KeySource::live ? sample_rate_ : sample->sample_rate()) * p.rate_scale /
                 (osc_frequency(static_cast<double>(p.note)) * 2.0 * std::numbers::pi);
    v.fm_last = 0.0f;
    // RESUME: the voice records the key's path from its tape time; a start
    // part-way in fades in (a live one when its sound begins).
    v.path = path;
    v.path_offset = tape_time;
    v.fade_in_left = at != nullptr ? declick_frames_ : 0u;
    v.fade_in_from = p.source == KeySource::live ? static_cast<std::int64_t>(shifter_latency_) : 0;
    if (p.source == KeySource::live) {
        v.shifter = free_shifters_[--free_count_];
        start_shifter(v, v.position, at != nullptr);
    } else {
        record(v, 0);
    }
    v.start_time = now;
    v.frames_played = 0;
    v.tape_end = tape;
    v.tape_fade = tape < 0 ? 0u : static_cast<std::uint32_t>(std::min<std::int64_t>(tape, declick_frames_));
    v.envelope.start(z.envelope_times);
    if (v.envelope.idle()) {
        free_slot(v);
    }
    return true;
}

void VoicePool::record(Voice& v, std::int64_t played) noexcept
{
    if (v.path == nullptr) {
        return;
    }
    const bool live = v.source == KeySource::live;
    PathSegment s;
    s.t0 = v.path_offset + static_cast<double>(played);
    s.position = live ? v.feed_position : v.position;
    s.rate = live ? v.feed_rate : v.rate;
    s.loop_start = v.loop.start;
    s.loop_end = v.loop.end;
    s.quiet = v.turn_left;
    s.mode = path_mode_of(v);
    v.path_mode = s.mode;
    // Issue #296: the next one for VARI alone, so a moving VARI takes at
    // most half of the path's segments over the whole tape.
    v.path_vari = v.vari;
    const double whole = zones_[v.zone].tapes[v.layer & 1u].length;
    v.path_next = played + std::max<std::int64_t>(vari_step, static_cast<std::int64_t>(whole / (KeyPath::capacity / 2)));
    push_segment(*v.path, s);
}

void VoicePool::truncate(KeyPath& path, double t) noexcept
{
    while (path.count > 0 && path.segments[(path.head + path.count - 1) % KeyPath::capacity].t0 >= t) {
        --path.count;
    }
}

void VoicePool::push_segment(KeyPath& path, const PathSegment& s) noexcept
{
    truncate(path, s.t0);
    if (path.count == KeyPath::capacity) { // the oldest goes
        path.head = (path.head + 1) % KeyPath::capacity;
        --path.count;
    }
    path.segments[(path.head + path.count) % KeyPath::capacity] = s;
    ++path.count;
}

VoicePool::PathSegment VoicePool::path_at(const KeyPath& path, double t) const noexcept
{
    // The newest segment from at or before t; before the oldest: its start.
    const PathSegment* s = &path.segments[path.head];
    for (std::uint32_t i = path.count; i-- > 0;) {
        const PathSegment& c = path.segments[(path.head + i) % KeyPath::capacity];
        if (c.t0 <= t) {
            s = &c;
            break;
        }
    }
    PathSegment out = *s;
    out.t0 = t;
    double left = std::max(0.0, t - s->t0);
    const double length = s->loop_end - s->loop_start;
    switch (s->mode) {
    case PathMode::straight:
        out.position = s->position + s->rate * left;
        break;
    case PathMode::fold: {
        // As the voice wraps: a read from inside (or before) the loop that
        // steps over its end goes on a loop length back, and the reverse.
        double u = s->position + s->rate * left;
        const bool wraps = s->rate >= 0.0 ? s->position < s->loop_end && u >= s->loop_end
                                          : s->position >= s->loop_start && u < s->loop_start;
        if (wraps && length > 0.0) {
            const double m = std::fmod(u - s->loop_start, length);
            u = s->loop_start + (m < 0.0 ? m + length : m);
        }
        out.position = u;
        break;
    }
    case PathMode::bounce: {
        // The voice's P-P rule (ping_pong_turn_due): it turns at the first
        // frame at or past a turn point, not within a turn's crossfade.
        double p = s->position;
        double r = s->rate;
        double quiet = static_cast<double>(s->quiet);
        const double ahead = std::min(static_cast<double>(turn_frames_) * std::fabs(r), 0.5 * length);
        const double lo = s->loop_start + ahead;
        const double hi = s->loop_end - ahead;
        for (std::uint32_t guard = 0; guard < (1u << 22); ++guard) {
            double k = r >= 0.0 ? (p >= hi ? 0.0 : std::ceil((hi - p) / r)) : (p <= lo ? 0.0 : std::ceil((p - lo) / -r));
            k = std::max(k, quiet);
            if (left < k) {
                p += r * left;
                quiet = std::max(0.0, quiet - left);
                break;
            }
            p += r * k;
            left -= k;
            r = -r;
            quiet = static_cast<double>(turn_frames_);
        }
        out.position = p;
        out.rate = r;
        out.quiet = static_cast<std::uint32_t>(std::ceil(quiet));
        break;
    }
    }
    return out;
}

double VoicePool::key_position(std::size_t zi, std::uint8_t note, std::int64_t now, SoundSlot layer) const noexcept
{
    const auto l = static_cast<std::size_t>(layer) & 1u;
    if (note > 127 || zi >= zone_count_ || zones_[zi].tapes[l].length <= 0.0) {
        return std::nan("");
    }
    const KeyPath* path = key_path(zi, note, l);
    if (path == nullptr || path->count == 0) {
        return std::nan("");
    }
    const LayerTape& t = zones_[zi].tapes[l];
    return path_at(*path, tape_used(t, t.keys[note], now)).position;
}

double VoicePool::tape_used(const LayerTape& t, const KeyTape& k, std::int64_t now) noexcept
{
    const double elapsed = static_cast<double>(std::max<std::int64_t>(0, now - k.since));
    if (k.down) {
        return std::min(t.length, k.used + elapsed);
    }
    if (t.rewind_per_frame <= 0.0) {
        return 0.0; // rewinds at once
    }
    return std::clamp(k.used - elapsed * t.rewind_per_frame, 0.0, t.length);
}

std::int64_t VoicePool::key_tape_left(std::size_t zi, std::uint8_t note, std::int64_t now, SoundSlot layer) const noexcept
{
    const auto l = static_cast<std::size_t>(layer) & 1u;
    if (note > 127 || zi >= zone_count_ || zones_[zi].tapes[l].length <= 0.0) {
        return -1;
    }
    const LayerTape& t = zones_[zi].tapes[l];
    return static_cast<std::int64_t>(std::floor(t.length - tape_used(t, t.keys[note], now)));
}

void VoicePool::note_off(std::size_t zi, std::uint8_t note, std::int64_t now) noexcept
{
    if (note > 127 || zi >= zone_count_) {
        return;
    }
    Zone& z = zones_[zi];
    z.last_key = now; // issue #417: BREATH's rest from here
    for (LayerTape& t : z.tapes) {
        KeyTape& key = t.keys[note];
        if (key.down) { // the tape starts rewinding
            key.used = tape_used(t, key, now);
            key.since = now;
            key.down = false;
        }
    }
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slot_idle(i)) {
            continue;
        }
        bool released = false;
        for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
            Voice& v = layers[i];
            if (v.carrier) { // issue #352: it plays on as long as its speech
                if (v.note == note && v.zone == zi) {
                    v.path = nullptr;
                }
                continue;
            }
            if (v.note == note && v.zone == zi && v.envelope.held() && !v.one_shot) { // ONE-SHOT plays on (issue #183)
                if (v.source == KeySource::speech && speech_release(v)) {
                    continue; // issue #350: it says the syllable's end, then stops by itself
                }
                v.envelope.release();
                released = true;
                v.path = nullptr; // RESUME: the key rewinds; its path stops here
                if (v.envelope.idle()) { // release time 0
                    free_slot(v);
                }
            }
        }
        if (released) { // the note's filter envelope too (ADR 0174), and its FM's (issue #170)
            filter_envelope(i).release();
            fm_envelope(i).release();
        }
        end_carrier(i);
        if (slot_idle(i)) {
            --active_;
        }
    }
}

bool VoicePool::legato(std::size_t zi, const SamplerZone& zone, const void* owner, const PitchSet* pitches,
                       const PitchSet* pitches_b, std::uint8_t from, std::uint8_t note, std::uint32_t glide_frames,
                       std::int64_t now) noexcept
{
    legato_uncached_[0] = legato_uncached_[1] = -1;
    speech_slide_[0] = speech_slide_[1] = 0;
    if (note > 127 || from > 127 || zi >= zone_count_) {
        return false;
    }
    // Issue #183: in SLICES each key is its own slice: a fresh note.
    if ((!zone.osc.on() && zone.slices.slicing()) || (!zone.b.osc.on() && zone.b.slices.slicing())) {
        return false;
    }
    // Issue #350: in SPEECH each note says its own syllable: a fresh note.
    // Issue #351: it slides from the pitch the old one sings now, and in ROBOT
    // so does an oscillator that carries it (issue #352).
    if (speech_of(zone, SoundSlot::a) != nullptr || speech_of(zone, SoundSlot::b) != nullptr) {
        for (std::size_t l = 0; l < 2; ++l) {
            const Voice* layer = l == 0 ? slots_array_.get() : b_array_.get();
            const Voice* old = nullptr;
            for (std::size_t i = 0; i < voices_; ++i) {
                const Voice& v = layer[i];
                const bool slides = v.source == KeySource::speech || (v.carrier && v.source == KeySource::osc);
                if (slides && v.note == from && v.zone == zi && v.envelope.held() &&
                    (old == nullptr || v.start_time >= old->start_time)) {
                    old = &v;
                }
            }
            if (old != nullptr) {
                speech_from_[l] = old->shift + glide_offset(*old, old->frames_played);
                speech_slide_[l] = glide_frames;
            }
        }
        return false;
    }
    // Issue #196: a keymap's note may be several zones, each its own slot: a
    // fresh note, unless they are all VARISPEED (issue #261).
    if (has_keymap(zone)) {
        return legato_keymap(zi, zone, from, note, glide_frames);
    }
    // The newest held voice of `from` in the zone.
    std::size_t slot = voices_;
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slot_idle(i)) {
            continue;
        }
        for (const Voice* layers : {slots_array_.get(), b_array_.get()}) {
            const Voice& v = layers[i];
            if (v.note == from && v.zone == zi && v.envelope.held() &&
                (slot == voices_ || v.serial > slots_array_[slot].serial)) {
                slot = i;
            }
        }
    }
    if (slot == voices_) {
        return false;
    }
    // Each sounding layer's pitch for `note` (B: + its offset, as note_on).
    const Zone& zm = zones_[zi];
    const int offset = zm.mod_b_offset ? zm.mod[zm.mod_count - 1].b_offset
                                       : std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset,
                                                    SamplerZone::max_b_offset);
    SoundView views[2] = {view_of(zone, SoundSlot::a), view_of(zone, SoundSlot::b)};
    Voice* layers[2] = {&slots_array_[slot], &b_array_[slot]};
    for (std::size_t l = 0; l < 2; ++l) { // issue #339: a note on a copy for the tempo slides on it
        const SoundView copy = tempo_view(zone, l == 0 ? SoundSlot::a : SoundSlot::b);
        if (copy.tempo_copy != nullptr && layers[l]->loop_sound == copy.sample) {
            views[l] = copy;
        }
    }
    int notes[2] = {static_cast<int>(note), static_cast<int>(note) + offset};
    std::size_t shifters = 0;
    for (std::size_t l = 0; l < 2; ++l) {
        const Voice& v = *layers[l];
        if (v.envelope.idle()) {
            continue;
        }
        if (notes[l] < 0 || notes[l] > 127) {
            return false; // B's pitch off the keyboard
        }
        const SoundView& s = views[l];
        switch (v.source) {
        case KeySource::osc:
            break;
        case KeySource::live:
            if (v.shifter == nullptr || s.sample == nullptr || v.sample != s.sample) {
                return false; // the sound changed since the note started
            }
            break;
        case KeySource::root:
        case KeySource::cached:
            if (s.sample == nullptr || v.loop_sound != s.sample || v.fade_in_left > 0 ||
                v.sample->frames() != s.sample->frames()) {
                return false;
            }
            shifters += v.live_pending ? 0u : 1u; // a waiting one holds its shifter already
            break;
        default: // a stale copy: the sound it was made from is gone
            return false;
        }
    }
    if (shifters > free_count_) {
        return false;
    }
    for (std::size_t l = 0; l < 2; ++l) {
        Voice& v = *layers[l];
        v.note = note; // the key now (note_off, FM)
        if (v.envelope.idle()) {
            continue;
        }
        const double target = static_cast<double>(notes[l]);
        const double heard = glide_offset(v, v.frames_played); // a slide in progress: from where it is
        v.path = nullptr; // RESUME: the key's path stops here
        if (v.source == KeySource::osc) {
            const double at = v.osc_note + heard;
            v.osc_note = target;
            v.shift = target - 60.0; // as pick() gives an oscillator
            start_glide(v, at - target, glide_frames);
            continue;
        }
        const SoundView& s = views[l];
        const double shift = target - static_cast<double>(s.root_key) + s.fine_tune_cents / 100.0;
        const double at = v.shift + heard;
        const double fm_scale = sample_rate_ / (osc_frequency(target) * 2.0 * std::numbers::pi); // shifter output frames
        v.shift = shift;
        start_glide(v, at - shift, glide_frames);
        // Issue #293 (ADR 0334): where it lands, once the slide is done.
        aim_landing(v, s, owner, l == 0 ? pitches : pitches_b, static_cast<std::uint8_t>(notes[l]), shift);
        if (v.source == KeySource::live) {
            v.fm_scale = fm_scale;
            continue;
        }
        // A root or cached voice: onto a live shifter, now, or (several
        // moving at once) at the next window with room; meanwhile it plays
        // on as it is.
        if (!v.live_pending) {
            v.shifter = free_shifters_[--free_count_];
            v.live_pending = true;
            ++live_pending_;
        }
        v.live_sample = s.sample;
        v.live_owner = owner;
        v.live_fm_scale = fm_scale;
        (void)try_to_live(v, now);
    }
    return true;
}

bool VoicePool::legato_keymap(std::size_t zi, const SamplerZone& zone, std::uint8_t from, std::uint8_t note,
                              std::uint32_t glide_frames) noexcept
{
    // Issue #261 (ADR 0307): a note on a keymap sound is a slot per layer
    // index; every slot holding `from` slides, if each of its sounding
    // layers can: a VARISPEED zone's (its rate) or an oscillator's. Anything
    // else (a cached, live or root copy of a zone that isn't VARISPEED, a
    // sample sound next to the keymap) plays a fresh note, as before.
    const Zone& zm = zones_[zi];
    const int offset = zm.mod_b_offset ? zm.mod[zm.mod_count - 1].b_offset
                                       : std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset,
                                                    SamplerZone::max_b_offset);
    const SoundView views[2] = {view_of(zone, SoundSlot::a), view_of(zone, SoundSlot::b)};
    const int notes[2] = {static_cast<int>(note), static_cast<int>(note) + offset};
    const auto holds = [&](std::size_t i) {
        for (const Voice* layers : {slots_array_.get(), b_array_.get()}) {
            const Voice& v = layers[i];
            if (!v.envelope.idle() && v.note == from && v.zone == zi && v.envelope.held()) {
                return true;
            }
        }
        return false;
    };
    // The zone of the keymap a VARISPEED layer plays, or nullptr.
    const auto zone_of = [&](const Voice& v, std::size_t l) -> const KeymapZone* {
        const Keymap* km = views[l].keymap;
        if (!v.varispeed || v.source != KeySource::root || km == nullptr || v.keymap_zone < 0) {
            return nullptr;
        }
        const auto k = static_cast<std::size_t>(v.keymap_zone);
        if (k >= km->size() || !km->varispeed(k) || v.loop_sound != km->playable(k)) {
            return nullptr; // the keymap changed since the note started
        }
        return &km->zones()[k];
    };
    std::size_t found = 0;
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slot_idle(i) || !holds(i)) {
            continue;
        }
        ++found;
        for (std::size_t l = 0; l < 2; ++l) {
            const Voice& v = l == 0 ? slots_array_[i] : b_array_[i];
            if (v.envelope.idle()) {
                continue;
            }
            if (notes[l] < 0 || notes[l] > 127) {
                return false; // B's pitch off the keyboard
            }
            if (v.source != KeySource::osc && zone_of(v, l) == nullptr) {
                return false;
            }
        }
    }
    if (found == 0) {
        return false;
    }
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slot_idle(i) || !holds(i)) {
            continue;
        }
        for (std::size_t l = 0; l < 2; ++l) {
            Voice& v = l == 0 ? slots_array_[i] : b_array_[i];
            v.note = note; // the key now (note_off, FM)
            if (v.envelope.idle()) {
                continue;
            }
            const double target = static_cast<double>(notes[l]);
            const double heard = glide_offset(v, v.frames_played); // a slide in progress: from where it is
            v.path = nullptr;
            if (v.source == KeySource::osc) {
                const double at = v.osc_note + heard;
                v.osc_note = target;
                v.shift = target - 60.0; // as pick() gives an oscillator
                start_glide(v, at - target, glide_frames);
                continue;
            }
            const KeymapZone& kz = *zone_of(v, l);
            const double shift = target - static_cast<double>(kz.root_key) + kz.fine_tune_cents / 100.0;
            const double at = v.shift + heard;
            v.shift = shift;
            v.base_rate = v.sample->sample_rate() / sample_rate_ * std::exp2(shift / 12.0);
            start_glide(v, at - shift, glide_frames);
            set_varispeed_rate(v, glide_offset(v, v.frames_played)); // from the pitch heard now
        }
    }
    return true;
}

void VoicePool::set_varispeed_rate(Voice& v, double semitones) noexcept
{
    v.unit_rate = semitones == 0.0 ? v.base_rate : v.base_rate * std::exp2(semitones / 12.0);
    const double r = v.unit_rate * v.vari; // issue #296
    v.rate = v.rate < 0.0 ? -r : r;
    v.feed_rate = v.rate;
    v.inv_abs_rate = 1.0 / r;
    if (v.turn_left > 0) { // a turn's old read slides too
        v.turn_rate = v.turn_rate < 0.0 ? -r : r;
    }
}

bool VoicePool::try_to_live(Voice& v, std::int64_t now) noexcept
{
    const std::int64_t window = now >= 0 ? now / live_window : -1;
    if (window != live_window_at_) {
        live_window_at_ = window;
        live_moves_left_ = live_moves;
    }
    if (live_moves_left_ == 0) {
        return false;
    }
    --live_moves_left_;
    v.live_pending = false;
    --live_pending_;
    to_live(v, v.live_sample, v.live_owner, v.shift + glide_offset(v, v.frames_played));
    v.fm_scale = v.live_fm_scale;
    return true;
}

void VoicePool::to_live(Voice& v, const Sample* sample, const void* owner, double semitones) noexcept
{
    // What the voice plays from its frame now on, through a shifter aligned
    // with it: the input fed from the position heard (the turn's crossfade,
    // the loop's seam and wraps fed as the voice would have played them),
    // heard from this frame on, so nothing jumps and the sound keeps its
    // timing. A copy has the zone's sample's frames: the same position in
    // the zone's sample.
    //
    // Issue #213 (ADR 0243): the shifter's output starts as what the voice
    // would play on as it is (the dry read, as the feed reads, from the
    // sound it plays now) and crossfades into the shifted input over its
    // next spectra, in place of a pre-roll (several spectra in this block).
    const Sample* const heard = v.sample;
    v.source = KeySource::live;
    ShifterState& state = *v.shifter; // taken by legato()
    const bool stereo = reads_stereo(*sample, v.channels); // issue #294: CHANNELS
    PitchShifter& shifter = stereo ? state.stereo : state.mono;
    const std::uint32_t n = shifter.aligned_frames(); // == shifter_lead_
    const std::int64_t at = v.frames_played;
    v.feed_position = v.position;
    v.feed_rate = v.rate;
    v.fade_in_left = 0;
    // Fed now, heard from `at`: their wraps and turns are heard shifter_lead_ after `played`.
    const std::int64_t played = at - static_cast<std::int64_t>(shifter_lead_);
    const auto feed_now = [&](std::uint32_t frames) {
        state.turn_head = 0;
        state.turn_count = 0;
        state.moves = 0;
        state.speeds = 0;
        state.fed_speed = std::fabs(v.feed_rate);
        switch (v.resampler) {
        case ResamplerKind::linear:
            if (stereo) {
                feed_any<LinearResampler, true>(v, v.linear, frames, played);
            } else {
                feed_any<LinearResampler, false>(v, v.linear, frames, played);
            }
            break;
        case ResamplerKind::sinc:
            if (stereo) {
                feed_any<SincResampler, true>(v, sinc_, frames, played);
            } else {
                feed_any<SincResampler, false>(v, sinc_, frames, played);
            }
            break;
        }
    };
    const std::uint32_t dry_frames = shifter.block_frames();
    const float* dry[2] = {feed_[0].data(), feed_[1].data()}; // a root voice: what it plays on is the input
    if (heard != sample) { // a copy: the copy's frames, as it would play them (the voice as it was again after)
        const Voice before = v;
        feed_now(dry_frames);
        v = before;
        for (std::uint32_t c = 0; c < (stereo ? 2u : 1u); ++c) {
            std::copy_n(feed_[c].data(), dry_frames, dry_[c].data());
        }
        dry[0] = dry_[0].data();
        dry[1] = dry_[1].data();
    }
    v.sample = sample;
    v.owner = owner;
    feed_now(n);
    const float* in[2] = {feed_[0].data(), feed_[1].data()};
    shifter.start_aligned(semitones, in, dry);
    state.applied = semitones;
    state.made = at;
    state.first = at;
}

void VoicePool::aim_landing(Voice& v, const SoundView& s, const void* owner, const PitchSet* pitches,
                            std::uint8_t note, double shift) noexcept
{
    // What a key press of `note` plays (pick()): the root at no shift, else
    // the current copy. A live key or a stale copy isn't clean: the layer
    // stays on its shifter, and the key is reported for its copy.
    KeySource source = KeySource::none;
    const Sample* sample = nullptr;
    const void* by = nullptr;
    if (shift == 0.0) {
        source = KeySource::root;
        sample = s.sample;
        by = owner;
    } else if (const Sample* key = s.tempo_copy != nullptr ? s.tempo_copy->key(note) : nullptr;
               key != nullptr && key->frames() == s.sample->frames()) { // issue #339
        source = KeySource::cached;
        sample = key;
        by = owner;
    } else if (pitches != nullptr && pitches->matches(s)) {
        const Sample* copy = pitches->current(note);
        if (copy != nullptr && copy->frames() == s.sample->frames() &&
            copy->channel_count() == s.sample->channel_count()) {
            source = KeySource::cached;
            sample = copy;
            by = pitches;
        }
    }
    if (source == KeySource::none) {
        legato_uncached_[v.layer] = note;
    }
    v.land_source = source;
    v.land_sample = sample;
    v.land_owner = by;
    // FM: one period of the note / 2 pi in frames of the sample (start_layer).
    v.land_fm_scale = sample != nullptr ? sample->sample_rate() / (osc_frequency(static_cast<double>(note)) * 2.0 *
                                                                   std::numbers::pi)
                                        : 0.0;
    // The chunks a live voice made ahead (FM's lookahead) keep their shift.
    v.land_min = v.source == KeySource::live && v.shifter != nullptr ? v.shifter->made : 0;
    switch (v.landing) {
    case Landing::fading_in:
        v.landing = Landing::fading_out; // a new slide: back to the shifter
        break;
    case Landing::fading_out:
        break; // then waits for this one
    case Landing::none:
    case Landing::waiting:
        v.landing = source != KeySource::none ? Landing::waiting : Landing::none;
        break;
    }
}

std::int64_t VoicePool::land_from(const Voice& v) const noexcept
{
    // The slide's last shift is set at the first chunk (counted from the
    // shifter's first frame) at or past its end, or later if chunks were
    // made ahead; it is heard fully shifter_lead_ frames on, when the input
    // fed with it comes out.
    const ShifterState& s = *v.shifter;
    const std::int64_t end = std::max(v.glide_at + static_cast<std::int64_t>(v.glide_len), v.land_min);
    const std::int64_t chunk = static_cast<std::int64_t>(shifter_chunk);
    const std::int64_t past = std::max<std::int64_t>(0, end - s.first);
    return s.first + (past + chunk - 1) / chunk * chunk + static_cast<std::int64_t>(shifter_lead_);
}

void VoicePool::land(Voice& v) noexcept
{
    v.source = v.xf_source;
    v.sample = v.xf_sample;
    v.owner = v.xf_owner;
    v.fm_scale = v.xf_fm_scale;
    // The read heard goes on plain: the feed's turn and pending moves are
    // the shifter's, dropped with it. Issue #296: at the zone's VARI now (the
    // shifter's output was turn_lead() frames behind it).
    const double r = v.unit_rate * v.vari;
    v.rate = v.rate < 0.0 ? -r : r;
    v.inv_abs_rate = 1.0 / r;
    v.feed_position = v.position;
    v.feed_rate = v.rate;
    v.turn_left = 0;
    v.turn_looped = false;
    v.landing = Landing::none;
    v.xf = 0;
    v.xf_source = KeySource::none;
    v.xf_sample = nullptr;
    v.xf_owner = nullptr;
    free_shifters_[free_count_++] = v.shifter;
    v.shifter = nullptr;
}

std::uint32_t VoicePool::render_landing(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t rest = frames - done;
        if (v.landing == Landing::none) {
            const std::uint32_t e = render_live(v, left + done, right + done, rest, false);
            return e == still_sounding ? e : done + e;
        }
        if (v.landing == Landing::waiting) {
            const std::int64_t wait = land_from(v) - v.frames_played;
            const ShifterState& s = *v.shifter;
            std::uint32_t n = 0;
            if (wait > 0) {
                n = static_cast<std::uint32_t>(std::min<std::int64_t>(wait, rest));
            } else if (v.loop_sound != zones_[v.zone].loop_sounds[v.layer]) {
                v.landing = Landing::none; // the sound changed: on the shifter for good
                v.land_source = KeySource::none;
                v.land_sample = nullptr;
                v.land_owner = nullptr;
                continue;
            } else if (s.turn_count != s.moves + s.speeds) {
                n = std::min(rest, shifter_chunk); // a P-P turn not heard yet: after it
            }
            if (n > 0) {
                const std::uint32_t e = render_live(v, left + done, right + done, n, false);
                if (e != still_sounding) {
                    return done + e;
                }
                done += n;
                continue;
            }
            v.xf_source = v.land_source;
            v.xf_sample = v.land_sample;
            v.xf_owner = v.land_owner;
            v.xf_fm_scale = v.land_fm_scale;
            v.land_source = KeySource::none;
            v.land_sample = nullptr;
            v.land_owner = nullptr;
            v.xf = 0;
            v.landing = Landing::fading_in;
        }
        const bool in = v.landing == Landing::fading_in;
        const std::uint32_t n = std::min(rest, in ? land_frames_ - v.xf : v.xf);
        if (n > 0) {
            const std::uint32_t e = render_live(v, left + done, right + done, n, true);
            if (e != still_sounding) {
                return done + e;
            }
            done += n;
        }
        if (in && v.xf == land_frames_) {
            land(v);
            if (done == frames) {
                return still_sounding;
            }
            const std::uint32_t e = render_sample(v, left + done, right + done, frames - done);
            return e == still_sounding ? e : done + e;
        }
        if (!in && v.xf == 0) { // back on the shifter: the new slide's landing, if any, waits
            v.xf_source = KeySource::none;
            v.xf_sample = nullptr;
            v.xf_owner = nullptr;
            v.landing = v.land_source != KeySource::none ? Landing::waiting : Landing::none;
        }
    }
    return still_sounding;
}

std::uint32_t VoicePool::render_live(Voice& v, float* left, float* right, std::uint32_t frames, bool xf) noexcept
{
    const bool stereo = reads_stereo(*v.sample, v.channels); // issue #294: CHANNELS
    switch (v.resampler) {
    case ResamplerKind::linear:
        if (xf) {
            return stereo ? render_shifted_any<LinearResampler, true, true>(v, v.linear, left, right, frames)
                          : render_shifted_any<LinearResampler, false, true>(v, v.linear, left, right, frames);
        }
        return stereo ? render_shifted_any<LinearResampler, true, false>(v, v.linear, left, right, frames)
                      : render_shifted_any<LinearResampler, false, false>(v, v.linear, left, right, frames);
    case ResamplerKind::sinc:
        if (xf) {
            return stereo ? render_shifted_any<SincResampler, true, true>(v, sinc_, left, right, frames)
                          : render_shifted_any<SincResampler, false, true>(v, sinc_, left, right, frames);
        }
        return stereo ? render_shifted_any<SincResampler, true, false>(v, sinc_, left, right, frames)
                      : render_shifted_any<SincResampler, false, false>(v, sinc_, left, right, frames);
    }
    return 0;
}

void VoicePool::release_all(std::int64_t now, std::uint32_t max_release_frames) noexcept
{
    release_zones(zone_count_, now, max_release_frames);
}

void VoicePool::release_zone(std::size_t z, std::int64_t now, std::uint32_t max_release_frames) noexcept
{
    if (z < zone_count_) {
        release_zones(z, now, max_release_frames);
    }
}

void VoicePool::release_zones(std::size_t only, std::int64_t now, std::uint32_t max_release_frames) noexcept
{
    const bool all = only >= zone_count_;
    for (std::size_t zi = 0; zi < zone_count_; ++zi) {
        if (!all && zi != only) {
            continue;
        }
        Zone& z = zones_[zi];
        z.breath.cancel_pending(now); // issue #417: one still to come doesn't
        for (LayerTape& t : z.tapes) {
            for (KeyTape& key : t.keys) {
                if (key.down) { // the tape starts rewinding
                    key.used = tape_used(t, key, now);
                    key.since = now;
                    key.down = false;
                }
            }
        }
    }
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slot_idle(i)) {
            continue;
        }
        if (all || slots_array_[i].zone == only) { // the note's filter envelope too (ADR 0174)
            filter_envelope(i).release_within(max_release_frames);
            fm_envelope(i).release_within(max_release_frames); // issue #170
        }
        for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
            Voice& v = layers[i];
            if (v.envelope.idle() || (!all && v.zone != only)) {
                continue;
            }
            if (v.envelope.held()) {
                v.path = nullptr; // RESUME: the key rewinds; its path stops here
            }
            if (v.carrier) { // issue #352: it ends with its speech
                continue;
            }
            // Issue #74: held or already releasing / fading, it ends within
            // the cap (a shorter release runs on as it is).
            v.envelope.release_within(max_release_frames);
            if (v.envelope.idle()) { // release time 0
                free_slot(v);
            }
        }
        end_carrier(i);
        if (slot_idle(i)) {
            --active_;
        }
    }
}

void VoicePool::cut_all() noexcept
{
    for (std::size_t z = 0; z < zone_count_; ++z) {
        zones_[z].breath.stop(); // issue #417
    }
    for (std::size_t s = 0; s < slots_; ++s) {
        for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
            Voice& v = layers[s];
            if (!v.envelope.idle() || v.shifter != nullptr) {
                free_slot(v);
            }
        }
        filters_[s].reset();
        filter_envs_[s] = FilterEnvelope{};
        fm_[s] = FmVoice{};
    }
    active_ = 0;
}

void VoicePool::set_envelope(std::size_t zi, const AmpEnvelopeSettings& amp) noexcept
{
    Zone& z = zones_[zi];
    if (amp == z.envelope_settings) {
        return;
    }
    z.envelope_settings = amp;
    z.envelope_times = AmpEnvelope::times(amp, sample_rate_); // the voices retime at their next render
}

void VoicePool::set_filter(std::size_t zi, const FilterSettings& filter) noexcept
{
    Zone& z = zones_[zi];
    if (filter == z.filter_settings) {
        return;
    }
    z.filter_settings = filter;
    z.filter_targets = VoiceFilter::targets(filter, sample_rate_); // the slots glide to it from their next chunk
}

void VoicePool::set_speech(std::size_t zi, const SamplerZone& zone) noexcept
{
    Zone& z = zones_[zi];
    const double ms[2] = {zone.speech_controls.correct_ms, zone.b.speech_controls.correct_ms};
    for (std::size_t l = 0; l < 2; ++l) {
        z.speech[l] = l == 0 ? zone.speech_controls : zone.b.speech_controls; // ROBOT's glide there (issue #352)
        clamp_speech_controls(z.speech[l]);
        if (ms[l] == z.correct_ms[l]) {
            continue;
        }
        z.correct_ms[l] = ms[l];
        // A one-pole; 0 ms: all of it at once; at the maximum: never.
        z.correct[l] = !(ms[l] > 0.0)                            ? 1.0
                       : ms[l] >= SpeechControls::max_correct_ms ? 0.0
                                                                 : 1.0 - std::exp(-static_cast<double>(SpeechGrains::control_frames) /
                                                                                  (ms[l] * 0.001 * sample_rate_));
    }
}

void VoicePool::set_fm(std::size_t zi, const FmSettings& fm) noexcept
{
    Zone& z = zones_[zi];
    if (fm == z.fm_settings) {
        return;
    }
    z.fm_settings = fm;
    z.fm_targets = fm_targets(fm, sample_rate_); // the slots follow from their next render
}

void VoicePool::set_pitch_env(std::size_t zi, const PitchEnvSettings& pitch_env) noexcept
{
    Zone& z = zones_[zi];
    if (pitch_env == z.pitch_env_settings) {
        return;
    }
    z.pitch_env_settings = pitch_env;
    if (z.mod == nullptr) { // else the sub-block's (apply_modulation)
        z.pitch_env = pitch_env_targets(pitch_env, sample_rate_); // the notes follow from their next piece
    }
}

double VoicePool::pitch_env_at(const PitchEnvTargets& t, std::int64_t start, std::int64_t time) noexcept
{
    const std::int64_t piece = clock_detail::floor_div(time, vari_step) * vari_step;
    const auto from = static_cast<double>(std::max<std::int64_t>(piece - start, 0));
    const auto to = static_cast<double>(piece + static_cast<std::int64_t>(vari_step) - start);
    const double share = std::exp(-t.falloff * 0.5 * (from + to));
    if (!(share >= pitch_env_floor)) {
        return 0.0; // over
    }
    return t.semitones == 0.0 ? 1.0 : std::exp2(t.semitones * share / 12.0);
}

void VoicePool::start_pitch_env(Voice& v, const Zone& z, std::int64_t now) noexcept
{
    v.pitch_env = false;
    if (!z.pitch_env.on()) {
        return; // off: as without it
    }
    if (const double ratio = pitch_env_at(z.pitch_env, now, now); ratio > 0.0) {
        v.pitch_env = true;
        v.vari *= ratio;
    }
}

void VoicePool::set_modulation(std::size_t zi, const ZoneModFrame* frames, std::uint32_t count,
                               std::int64_t block_start, std::uint32_t sub_block, bool b_offset) noexcept
{
    if (zi >= zone_count_) {
        return;
    }
    Zone& z = zones_[zi];
    if (frames == nullptr || count == 0 || sub_block == 0) {
        if (z.mod != nullptr) { // back to the zone's own values
            z.mod = nullptr;
            z.mod_count = 0;
            z.mod_b_offset = false;
            z.mix_target[0] = z.base_mix[0];
            z.mix_target[1] = z.base_mix[1];
            z.envelope_times = AmpEnvelope::times(z.envelope_settings, sample_rate_);
            z.filter_targets = VoiceFilter::targets(z.filter_settings, sample_rate_);
            z.osc_semitones[0] = z.base_osc[0];
            z.osc_semitones[1] = z.base_osc[1];
            z.fm_targets = fm_targets(z.fm_settings, sample_rate_);
            z.pitch_env = pitch_env_targets(z.pitch_env_settings, sample_rate_); // issue #333
        }
        return;
    }
    z.mod = frames;
    z.mod_count = count;
    z.mod_start = block_start;
    z.mod_sub_block = sub_block;
    z.mod_b_offset = b_offset;
}

std::uint32_t VoicePool::apply_modulation(Zone& z, std::int64_t at, bool filter_heard) noexcept
{
    const std::int64_t rel = at > z.mod_start ? at - z.mod_start : 0;
    const auto sub = static_cast<std::int64_t>(z.mod_sub_block);
    auto k = static_cast<std::uint32_t>(std::min<std::int64_t>(rel / sub, z.mod_count - 1));
    const ZoneModFrame& f = z.mod[k];
    z.mix_target[0] = f.balance.a;
    z.mix_target[1] = f.balance.b;
    z.envelope_times = f.envelope;
    z.filter_targets = f.filter;
    z.osc_semitones[0] = f.osc_semitones[0];
    z.osc_semitones[1] = f.osc_semitones[1];
    z.fm_targets = f.fm;
    z.pitch_env = f.pitch_env; // issue #333
    auto n = static_cast<std::uint32_t>(sub - rel % sub);
    // Issue #119: the sub-blocks after it that change nothing this voice
    // hears render with it, as one stretch.
    filter_heard = filter_heard || f.filter.on;
    while (k + 1 < z.mod_count) {
        const ZoneModFrame& next = z.mod[k + 1];
        if (!(next.envelope == f.envelope) || next.balance.a != f.balance.a || next.balance.b != f.balance.b ||
            (filter_heard && !(next.filter == f.filter)) ||
            next.osc_semitones[0] != f.osc_semitones[0] || next.osc_semitones[1] != f.osc_semitones[1] ||
            !(next.fm == f.fm) || !(next.pitch_env == f.pitch_env)) {
            break;
        }
        n += z.mod_sub_block;
        ++k;
    }
    return n;
}

void VoicePool::restart_fresh(std::size_t s, const Zone& z) noexcept
{
    for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
        Voice& v = layers[s];
        if (!v.envelope.held() || v.carrier) { // not started, or already let go at its first frame: as it is
            continue;
        }
        v.envelope.start(z.envelope_times);
        v.mix = v.unbalanced ? 1.0f : z.mix_target[v.layer];
        if (v.envelope.idle()) {
            free_slot(v);
        }
    }
    end_carrier(s); // issue #352
    if (filter_envs_[s].envelope.stage() != AmpEnvelope::Stage::release) { // let go at its first frame: as it is
        start_filter_envelope(s, z.filter_targets, filter_envs_[s].velocity);
    }
    filters_[s].start(z.filter_targets, filter_level(s), filter_note(s, z.filter_targets));
    if (fm_[s].envelope.stage() != AmpEnvelope::Stage::release) { // issue #170: as the filter envelope
        start_fm(s, z.fm_targets, fm_[s].velocity);
    }
}

void VoicePool::set_direction(std::size_t zi, PlayDirection a, PlayDirection b) noexcept
{
    // Voices follow when they are next rendered (render_voice), each at its
    // own next turn point.
    zones_[zi].directions[0] = a;
    zones_[zi].directions[1] = b;
}

void VoicePool::set_loop(std::size_t zi, const SamplerZone& zone) noexcept
{
    set_loop(zi, view_of(zone, SoundSlot::a), view_of(zone, SoundSlot::b));
}

void VoicePool::set_loop(std::size_t zi, const SoundView& a, const SoundView& b) noexcept
{
    Zone& z = zones_[zi];
    for (std::size_t l = 0; l < 2; ++l) {
        const SoundView& sound = l == 0 ? a : b;
        if (sound.sample == nullptr) {
            z.loops[l] = {};
            z.loop_sounds[l] = nullptr;
            continue;
        }
        z.loops[l] = resolve_loop(*sound.loop, *sound.sample, *sound.shape_readout, sound.source != nullptr);
        z.loop_sounds[l] = sound.sample;
    }
}

bool VoicePool::wants_turn(const Voice& v) const noexcept
{
    const double rate = v.source == KeySource::live ? v.feed_rate : v.rate;
    // P-P turns at the loop's points (loop_step); P-P without the loop plays
    // forward (it is refused: direction_refusal).
    PlayDirection direction = zones_[v.zone].directions[v.layer];
    if (direction == PlayDirection::ping_pong) {
        if (v.loop.on) {
            return false;
        }
        direction = PlayDirection::forward;
    }
    return v.turn_left == 0 && (rate < 0.0) != (direction == PlayDirection::reverse);
}

bool VoicePool::ping_pong_turn_due(const Voice& v, double position, double rate) const noexcept
{
    // Turned turn_frames() before the point (at most half the loop), so the
    // old direction's read fades out as it reaches the point.
    const double ahead = std::min(static_cast<double>(turn_frames_) * std::fabs(rate), 0.5 * v.loop.length());
    return rate >= 0.0 ? position >= v.loop.end - ahead : position <= v.loop.start + ahead;
}

bool VoicePool::in_seam(const Voice& v, const LoopPoints& loop, double position, double rate) const noexcept
{
    if (!loop.on || !(loop.crossfade > 0.0) || zones_[v.zone].directions[v.layer] == PlayDirection::ping_pong) {
        return false;
    }
    const double step = std::fabs(rate);
    return position >= loop.end - loop.crossfade - step && position < loop.end + step;
}

void VoicePool::adopt_loop(Voice& v, double position, double rate, std::int64_t played) noexcept
{
    const LoopPoints& target = zones_[v.zone].loops[v.layer];
    if (v.loop_sound != zones_[v.zone].loop_sounds[v.layer] || v.loop == target || v.turn_left > 0) {
        return;
    }
    if (in_seam(v, v.loop, position, rate) || in_seam(v, target, position, rate)) {
        return; // within a seam's crossfade: wait until it is passed
    }
    v.loop = target;
    record(v, played); // RESUME: the path follows the new loop
}

void VoicePool::loop_step(Voice& v, std::int64_t played) noexcept
{
    if (!v.loop.on || v.turn_left > 0) {
        return;
    }
    const bool live = v.source == KeySource::live;
    const double position = live ? v.feed_position : v.position;
    const double rate = live ? v.feed_rate : v.rate;
    if (ping_pong(v)) {
        if (ping_pong_turn_due(v, position, rate)) {
            turn(v, played);
        }
        return;
    }
    // Left behind by moved points: crossfade back into the loop.
    const LoopPoints& loop = v.loop;
    if (rate >= 0.0 && position >= loop.end) {
        jump(v, loop.start, played);
    } else if (rate < 0.0 && position < loop.start) {
        jump(v, std::max(loop.start, loop.end - loop.crossfade - std::fabs(rate)), played);
    }
}

void VoicePool::push_pending(Voice& v, const ShifterState::Pending& p) noexcept
{
    ShifterState& s = *v.shifter;
    if (s.turn_count == ShifterState::max_turns) { // a tiny loop on a live voice: hear the oldest now
        hear_pending(v, s.turn_at[s.turn_head], v.position, v.rate);
        s.turn_head = (s.turn_head + 1) % ShifterState::max_turns;
        --s.turn_count;
    }
    s.turn_at[(s.turn_head + s.turn_count) % ShifterState::max_turns] = p;
    ++s.turn_count;
    s.speeds += p.speed ? 1u : 0u;
    s.moves += p.flip || p.speed ? 0u : 1u;
}

void VoicePool::hear_pending(Voice& v, const ShifterState::Pending& p, double& position, double& rate) noexcept
{
    if (p.flip) {
        rate = -rate;
    } else if (p.speed) { // issue #296
        rate = rate < 0.0 ? -p.position : p.position;
        v.inv_abs_rate = 1.0 / p.position;
        --v.shifter->speeds;
    } else {
        position = p.position;
        --v.shifter->moves;
    }
}

void VoicePool::set_vari(std::size_t zi, double vari) noexcept
{
    if (zi >= zone_count_ || vari != vari) {
        return;
    }
    Vari& s = zones_[zi].vari;
    if (vari != s.setting) {
        s.setting = vari;
        s.base = std::log2(std::clamp(vari, min_vari, max_vari));
    }
    if (s.fresh) { // nothing has played yet: there at once
        s.fresh = false;
        std::fill(std::begin(s.window), std::end(s.window), s.base);
        s.target = s.octaves = s.base;
        s.now = std::exp2(s.base);
    }
}

double VoicePool::vari_at(const Vari& s, std::int64_t time) noexcept
{
    if (!s.moving) {
        return s.now;
    }
    const std::int64_t p = clock_detail::floor_div(time, vari_step) - s.first;
    return s.curve[std::clamp<std::int64_t>(p, 0, static_cast<std::int64_t>(s.count) - 1)];
}

std::uint32_t VoicePool::prepare_vari(std::int64_t start, std::uint32_t frames) noexcept
{
    bool settled = true;
    for (std::size_t zi = 0; zi < zone_count_; ++zi) {
        Zone& z = zones_[zi];
        z.vari.moving = false;
        settled = settled && z.mod == nullptr && vari_settled(z.vari);
    }
    if (settled) {
        return frames; // every zone stays as it is
    }
    constexpr std::uint32_t most = (Vari::max_pieces - 1) * vari_step;
    frames = std::min(frames, most);
    const std::int64_t first = clock_detail::floor_div(start, vari_step);
    const std::int64_t last = clock_detail::floor_div(start + frames - 1, vari_step);
    for (std::size_t zi = 0; zi < zone_count_; ++zi) {
        Zone& z = zones_[zi];
        Vari& s = z.vari;
        if (z.mod == nullptr && vari_settled(s)) {
            continue;
        }
        s.first = first;
        s.count = static_cast<std::uint32_t>(last - first + 1);
        for (std::int64_t p = first; p <= last; ++p) {
            if (p > s.piece) { // else begun in the last render
                s.piece = p;
                double target = s.base;
                if (z.mod != nullptr) { // the sub-block's at the piece's first frame
                    const std::int64_t k = (p * vari_step - z.mod_start) / static_cast<std::int64_t>(z.mod_sub_block);
                    target = z.mod[std::clamp<std::int64_t>(k, 0, static_cast<std::int64_t>(z.mod_count) - 1)].vari_octaves;
                }
                s.steady = target != s.target ? 1u : std::min(s.steady + 1, Vari::max_window);
                s.target = target;
                const double oldest = s.window[s.next];
                s.window[s.next] = target;
                s.next = s.next + 1 < vari_window_ ? s.next + 1 : 0;
                const double octaves = s.steady >= vari_window_
                                           ? target // landed: exactly
                                           : s.octaves + (target - oldest) / static_cast<double>(vari_window_);
                if (octaves != s.octaves) {
                    s.octaves = octaves;
                    s.now = std::clamp(std::exp2(octaves), min_vari, max_vari);
                }
            }
            s.curve[p - first] = s.now;
            s.moving = s.moving || s.now != s.curve[0];
        }
    }
    return frames;
}

void VoicePool::apply_vari(Voice& v, double vari) noexcept
{
    v.vari = vari;
    if (v.source == KeySource::osc) {
        return; // read by render_osc
    }
    const double r = v.unit_rate * vari;
    v.feed_rate = v.feed_rate < 0.0 ? -r : r;
    if (v.turn_left > 0) { // a turn's old read too
        v.turn_rate = v.turn_rate < 0.0 ? -r : r;
    }
    if (v.source != KeySource::live) { // a live voice hears it when its input comes out (make_shifted)
        v.rate = v.rate < 0.0 ? -r : r;
        v.feed_rate = v.rate;
        v.inv_abs_rate = 1.0 / r;
    }
}

void VoicePool::turn(Voice& v, std::int64_t played) noexcept
{
    // A live voice turns its shifter's input; a plain one its output. The
    // new direction reads on from the same position; the old one fades out.
    const bool live = v.source == KeySource::live;
    double& rate = live ? v.feed_rate : v.rate;
    double& position = live ? v.feed_position : v.position;
    v.turn_position = position;
    v.turn_rate = rate;
    v.turn_looped = v.loop.on && !ping_pong(v); // in a FWD / REV loop the old read loops too
    rate = -rate;
    v.turn_left = turn_frames_;
    // RESUME (issue #26): a P-P turn is on the path already (PathMode::bounce).
    if (!ping_pong(v)) {
        record(v, played);
    }
    if (!live) {
        return;
    }
    // Turned as the input fed at output frame `played` (its frames_played
    // count): heard shifter_lead_ frames later.
    push_pending(v, {played + shifter_lead_, 0.0, true});
}

void VoicePool::jump(Voice& v, double target, std::int64_t played) noexcept
{
    const bool live = v.source == KeySource::live;
    double& position = live ? v.feed_position : v.position;
    v.turn_position = position;
    v.turn_rate = live ? v.feed_rate : v.rate;
    v.turn_looped = false; // the old read is outside the loop
    position = target;
    v.turn_left = turn_frames_;
    record(v, played);
    if (live) {
        push_pending(v, {played + shifter_lead_, target, false});
    }
}

float VoicePool::slot_level(std::size_t s) const noexcept
{
    float level = 0.0f;
    for (const Voice* layers : {slots_array_.get(), b_array_.get()}) {
        const Voice& v = layers[s];
        if (!v.envelope.idle() && !v.carrier) {
            level = std::max(level, v.envelope.level() * v.velocity);
        }
    }
    return level;
}

std::size_t VoicePool::choose_victim() const noexcept
{
    // 1. The quietest released voice (ties: the oldest). A pair is released
    // when neither of its layers is held.
    std::size_t best = voices_;
    float best_level = 0.0f;
    for (std::size_t i = 0; i < voices_; ++i) {
        const Voice& a = slots_array_[i];
        const Voice& b = b_array_[i];
        const bool released = (a.envelope.stage() == AmpEnvelope::Stage::release ||
                               b.envelope.stage() == AmpEnvelope::Stage::release) &&
                              (!a.envelope.held() || a.carrier) && (!b.envelope.held() || b.carrier);
        if (!released) {
            continue;
        }
        const float level = slot_level(i);
        if (best == voices_ || level < best_level || (level == best_level && a.serial < slots_array_[best].serial)) {
            best = i;
            best_level = level;
        }
    }
    if (best != voices_) {
        return best;
    }
    // 2. The oldest voice.
    best = 0;
    for (std::size_t i = 1; i < voices_; ++i) {
        if (slots_array_[i].serial < slots_array_[best].serial) {
            best = i;
        }
    }
    return best;
}

std::size_t VoicePool::free_fade_slot() noexcept
{
    std::size_t best = voices_;
    float best_level = 0.0f;
    for (std::size_t i = voices_; i < slots_; ++i) {
        if (slot_idle(i)) {
            return i;
        }
        const float level = slot_level(i);
        if (i == voices_ || level < best_level) {
            best = i;
            best_level = level;
        }
    }
    ++fade_cuts_;
    return best;
}

bool VoicePool::uses(const void* owner) const noexcept
{
    // Issue #293: a landing's copy (to come, or crossfading) is held too.
    const auto holds = [owner](const Voice& v) {
        return !v.envelope.idle() &&
               (v.owner == owner || (owner != nullptr && (v.land_owner == owner || v.xf_owner == owner)));
    };
    for (std::size_t i = 0; i < slots_; ++i) {
        if (holds(slots_array_[i]) || holds(b_array_[i])) {
            return true;
        }
    }
    return false;
}

VoiceInfo VoicePool::layer_info(const Voice& v) const noexcept
{
    VoiceInfo info;
    info.stage = v.envelope.stage();
    info.note = v.note;
    info.velocity = v.velocity;
    info.envelope_level = v.envelope.level();
    info.start_time = v.start_time;
    info.frames_played = v.frames_played;
    info.tape_left = v.tape_end < 0 ? -1 : std::max<std::int64_t>(0, v.tape_end - v.frames_played);
    info.position = v.source == KeySource::osc ? v.osc.heard_phase(v.wave, v.osc_step) : v.position; // an oscillator: its phase (0-1)
    info.rate = v.source == KeySource::osc ? v.osc_step : v.rate;          // and its phase step
    info.turning = v.turn_left > 0;
    info.loop = v.loop;
    info.source = v.source;
    info.shift_semitones = v.shift;
    info.sample = v.sample;
    info.owner = v.owner;
    info.sound = v.layer == 0 ? SoundSlot::a : SoundSlot::b;
    info.mix = v.mix;
    info.zone = v.zone;
    info.glide_semitones = glide_offset(v, v.frames_played); // ADR 0205
    info.glide_left =
        v.glide_len == 0 ? 0 : std::max<std::int64_t>(0, v.glide_at + static_cast<std::int64_t>(v.glide_len) - v.frames_played);
    info.will_land = v.landing == Landing::waiting; // issue #293
    info.landing = v.landing == Landing::fading_in || v.landing == Landing::fading_out;
    if (v.slice && v.source != KeySource::osc) { // issue #183
        info.slice = true;
        info.one_shot = v.one_shot;
        info.slice_from = v.read_lo + 1.0;
        info.slice_to = v.read_end;
    }
    if (v.source == KeySource::speech) { // issue #350
        info.syllable = v.speech.syllable();
        info.vowel_held = v.speech.holding();
        info.speech_leaving = v.speech.leaving();
        info.speech_loops = v.speech.loops(); // issue #423
        info.speech_reversed = v.speech.reversed();
        if (const WorldReader* w = world_reader(v); w != nullptr) { // issue #420: the WORLD place
            info.speech_world = true;
            info.vowel_held = w->holding();
            info.speech_leaving = w->leaving();
        }
    }
    info.carrier = v.carrier; // issue #352
    info.keymap_zone = v.keymap_zone; // issue #196
    info.out_left = v.out_l;
    info.out_right = v.out_r;
    info.varispeed = v.source != KeySource::osc && v.varispeed; // issue #261
    info.channels = v.source != KeySource::osc ? v.channels : SoundChannels::stereo; // issue #294
    return info;
}

VoiceInfo VoicePool::info(std::size_t slot) const noexcept
{
    if (slot >= slots_) {
        return {};
    }
    const Voice& a = slots_array_[slot];
    const Voice& b = b_array_[slot];
    VoiceInfo i = layer_info(a.envelope.idle() && !b.envelope.idle() ? b : a);
    i.filter_cutoff_hz = filters_[slot].active() && !slot_idle(slot) ? filters_[slot].cutoff_hz() : 0.0;
    i.filter_envelope_level = slot_idle(slot) ? 0.0f : filter_envelope_now(slot);
    fm_info(slot, i);
    return i;
}

VoiceInfo VoicePool::info(std::size_t slot, SoundSlot layer) const noexcept
{
    if (slot >= slots_) {
        return {};
    }
    VoiceInfo i = layer_info(layer == SoundSlot::a ? slots_array_[slot] : b_array_[slot]);
    i.filter_cutoff_hz = filters_[slot].active() && !slot_idle(slot) ? filters_[slot].cutoff_hz() : 0.0;
    i.filter_envelope_level = slot_idle(slot) ? 0.0f : filter_envelope_now(slot);
    fm_info(slot, i);
    return i;
}

void VoicePool::fm_info(std::size_t slot, VoiceInfo& i) const noexcept
{
    if (slot_idle(slot)) {
        return;
    }
    const FmVoice& f = fm_[slot];
    AmpEnvelope e = f.envelope; // caught up on a copy
    e.skip(f.behind);
    i.fm_envelope_level = e.level();
    i.fm_index = f.amount * static_cast<double>(e.level()) * static_cast<double>(f.scale);
}

void VoicePool::fm_run(std::size_t s, const Zone& z, std::uint32_t frames) noexcept
{
    FmVoice& f = fm_[s];
    AmpEnvelope& envelope = fm_envelope(s); // caught up
    // The note's frequency: the key, plus A's OCT and cents when A is an
    // oscillator (read per render, as the oscillator's).
    const Voice& a = slots_array_[s];
    // An oscillator that carries A's speech: its own (issue #352).
    const Voice& b = b_array_[s];
    double note = static_cast<double>(a.note);
    if (a.carried) {
        note = b.carrier && b.source == KeySource::osc ? b.osc_note + z.osc_semitones[1] : note;
    } else if (a.source == KeySource::osc || a.source == KeySource::speech) {
        note += z.osc_semitones[0];
    }
    const double unit_step = z.fm_targets.ratio * osc_frequency(note) / sample_rate_;
    // GLIDE (ADR 0205): the operator follows the note's slide frame by frame.
    const Voice& g = !a.envelope.idle() ? a : b_array_[s];
    const bool gliding = g.glide_len > 0 && g.frames_played < g.glide_at + static_cast<std::int64_t>(g.glide_len);
    const double glide_scale = z.fm_targets.ratio / sample_rate_;
    // VARI (issue #296): times the zone's, frame by frame while it moves.
    // The pitch envelope (issue #333): times the note's, as its layers take
    // it (held for each vari_step piece).
    const bool pitch_env = g.pitch_env;
    const bool moving = z.vari.moving || pitch_env;
    const std::int64_t time = g.start_time + g.frames_played;
    std::int64_t env_piece = INT64_MIN;
    double env_ratio = 1.0;
    const auto speed_at = [&](std::int64_t at) noexcept {
        double r = vari_at(z.vari, at);
        if (pitch_env) {
            if (const std::int64_t p = clock_detail::floor_div(at, vari_step); p != env_piece) {
                env_piece = p;
                const double e = pitch_env_at(z.pitch_env, g.start_time, at);
                env_ratio = e > 0.0 ? e : 1.0;
            }
            r *= env_ratio;
        }
        return r;
    };
    double step = std::min(unit_step * speed_at(time), fm_max_step);
    const double amount = z.fm_targets.amount;
    const double feedback = z.fm_targets.feedback;
    const double c = fm_coeff_;
    const double scale = static_cast<double>(f.scale);
    double phase = f.phase;
    double y1 = f.y1;
    double y2 = f.y2;
    double y3 = f.y3;
    double index = f.amount;
    double fb = f.feedback;
    if (fb == 0.0 && feedback == 0.0 && index == amount && !gliding && !moving) {
        // No feedback, AMOUNT settled: the frames don't wait on each other.
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double env = envelope.idle() ? 0.0 : static_cast<double>(envelope.next());
            const double y = fm_sine(phase);
            phase += step;
            phase -= phase >= 1.0 ? 1.0 : 0.0;
            fm_buf_[i] = static_cast<float>(index * env * scale * y);
            y3 = y2;
            y2 = y1;
            y1 = y;
        }
        frames = 0; // done
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (index != amount) { // glides to AMOUNT, landing on it within 1e-6
            index += (amount - index) * c;
            if (std::fabs(amount - index) < 1e-6) {
                index = amount;
            }
        }
        if (fb != feedback) {
            fb += (feedback - fb) * c;
            if (std::fabs(feedback - fb) < 1e-6) {
                fb = feedback;
            }
        }
        if (gliding || moving) {
            const double unit =
                gliding ? glide_scale * osc_frequency(note + glide_offset(g, g.frames_played + static_cast<std::int64_t>(i)))
                        : unit_step;
            step = std::min(unit * speed_at(time + static_cast<std::int64_t>(i)), fm_max_step);
        }
        const double env = envelope.idle() ? 0.0 : static_cast<double>(envelope.next());
        // FEEDBACK from the outputs two and three frames back (not one and
        // two): two chains that don't wait on each other, twice as fast.
        const double y = fm_sine(phase + fb * 0.5 * (y2 + y3) * (0.5 / std::numbers::pi));
        y3 = y2;
        y2 = y1;
        y1 = y;
        phase += step;
        phase -= phase >= 1.0 ? 1.0 : 0.0;
        fm_buf_[i] = static_cast<float>(index * env * scale * y);
    }
    f.step = step;
    f.phase = phase;
    f.y1 = y1;
    f.y2 = y2;
    f.y3 = y3;
    f.amount = index;
    f.feedback = fb;
    fm_base_[0] = slots_array_[s].frames_played;
    fm_base_[1] = b_array_[s].frames_played;
    fm_mod_ = fm_buf_;
}

namespace {

[[nodiscard]] inline bool inside(double position, double end) noexcept
{
    return position > -1.0 && position < end;
}

// Within (lo, end): a slice's read (issue #183); lo -1: the whole sound.
[[nodiscard]] inline bool inside(double position, double lo, double end) noexcept
{
    return position > lo && position < end;
}

// The seam of a FWD / REV loop (issue #22): LoopSeam (loop.hpp), shared with
// the audition voice (issue #105).
using Seam = LoopSeam;

// CHANNELS (issue #294): a read of channel c, or with `sum` set (MONO) the
// average of c and sum. A stereo read passes nullptr (known at compile time).
template <Resampler R>
[[nodiscard]] inline float read_one(R& resampler, const float* c, const float* sum, double position,
                                    double rate) noexcept
{
    if (sum == nullptr) {
        return resampler.read(c, position, rate);
    }
    float a = 0.0f;
    float b = 0.0f;
    resampler.read_pair(c, sum, position, rate, a, b);
    return 0.5f * (a + b);
}

template <Resampler R>
[[nodiscard]] inline float read_seam(R& resampler, const float* c, double position, double rate, const Seam& seam,
                                     float w, const float* sum = nullptr) noexcept
{
    const float a = read_one(resampler, c, sum, position, rate);
    return w == 1.0f ? a : a * w + read_one(resampler, c, sum, position - seam.length, rate) * (1.0f - w);
}

// read_seam of both sides of a stereo read.
template <Resampler R>
inline void read_seam_pair(R& resampler, const float* c0, const float* c1, double position, double rate,
                           const Seam& seam, float w, float& l, float& r) noexcept
{
    resampler.read_pair(c0, c1, position, rate, l, r);
    if (w != 1.0f) {
        float l2 = 0.0f;
        float r2 = 0.0f;
        resampler.read_pair(c0, c1, position - seam.length, rate, l2, r2);
        l = l * w + l2 * (1.0f - w);
        r = r * w + r2 * (1.0f - w);
    }
}

// A FWD / REV loop's step: a read that steps over the end (forward) or below
// the start (back) from inside the loop goes on a loop length away. A read
// outside the loop goes on as it is (VoicePool::loop_step brings it back).
[[nodiscard]] inline double wrap(double position, double rate, const LoopPoints& loop) noexcept
{
    return loop_wrap(position, rate, loop);
}

// True if a looped read heads for an end of the sound with no loop point in
// the way: only then does it take the end fade.
[[nodiscard]] inline bool heads_out(double position, double rate, const LoopPoints& loop) noexcept
{
    return rate >= 0.0 ? position >= loop.end : position < loop.start;
}

// FM (issue #170): where a read at `p` moved by `off` frames reads: folded
// into `fold` (a FWD / REV loop) when p is inside it, and held within the
// sound's playable positions [-1, end].
[[nodiscard]] inline double fm_read_at(double p, double off, double end, const LoopPoints* fold) noexcept
{
    double q = p + off;
    if (fold != nullptr && p >= fold->start && p < fold->end && (q < fold->start || q >= fold->end)) {
        const double length = fold->end - fold->start;
        if (length > 0.0) {
            const double u = q - fold->start;
            q = fold->start + (u - length * std::floor(u / length));
        }
    }
    return q < -1.0 ? -1.0 : q > end ? end : q;
}

} // namespace

template <Resampler R, bool Stereo, bool Looped, bool Fm>
VoicePool::Rendered VoicePool::render_voice(Voice& v, R& resampler, float* left, float* right,
                                            std::uint32_t frames) noexcept
{
    // Direction turns (issue #16): a voice turns when the zone's direction
    // differs from its own and no crossfade is in progress; a change during
    // a crossfade waits for it to end (so the gains never kink). The loop
    // (issue #22) turns P-P voices at its points, and brings back a voice
    // that moved points left behind, the same way. A moved loop is taken at
    // the first frame it may be (adopt_loop), rendering frame by frame while
    // it waits, so when it lands does not depend on how a render is split.
    // A slice (issue #183) reads (read_lo, read_end) only.
    const double end = v.slice ? v.read_end : static_cast<double>(v.sample->frames());
    const double lo = v.slice ? v.read_lo : -1.0;
    std::uint32_t done = 0;
    while (done < frames) {
        bool waiting = false;
        if (loop_pending(v)) {
            adopt_loop(v, v.position, v.rate, v.frames_played);
            if (v.loop.on != Looped) {
                return {done, false}; // the loop went on or off: render the rest the other way
            }
            waiting = loop_pending(v);
        }
        if (v.path != nullptr && path_mode_of(v) != v.path_mode) {
            record(v, v.frames_played); // RESUME: into or out of P-P
        }
        if (v.turn_left == 0) {
            if (wants_turn(v)) {
                turn(v, v.frames_played);
            } else if constexpr (Looped) {
                loop_step(v, v.frames_played);
            }
        }
        const bool turning = v.turn_left > 0;
        const Rendered r =
            turning ? render_plain<R, Stereo, true, Looped, Fm>(v, resampler, left + done, right + done,
                                                                 std::min(frames - done, v.turn_left))
                    : render_plain<R, Stereo, false, Looped, Fm>(v, resampler, left + done, right + done,
                                                                  waiting ? 1u : frames - done);
        if (r.ended) {
            return {done + r.frames, true};
        }
        done += r.frames;
        if (turning) {
            if (v.turn_left == 0 && !inside(v.position, lo, end)) {
                return {done, true}; // the new direction ran out during the crossfade
            }
        } else if (r.frames == 0) {
            break; // cannot happen (a due P-P turn is taken above); never spin
        }
    }
    return {frames, false};
}

template <Resampler R, bool Stereo, bool Turning, bool Looped, bool Fm>
VoicePool::Rendered VoicePool::render_plain(Voice& v, R& resampler, float* left, float* right,
                                            std::uint32_t frames) noexcept
{
    const Sample& sample = *v.sample;
    // CHANNELS (issue #294): L / R read one channel, MONO both (m1).
    const ChannelReads reads = channel_reads(sample, v.channels);
    const float* c0 = reads.c0;
    const float* c1 = reads.c1;
    const float* m1 = Stereo ? nullptr : reads.sum;
    // Playable positions are (-1, frames): the last frame interpolates
    // towards the trailing guard zero (the first one, in reverse, towards
    // the leading one). A slice (issue #183): (its first frame - 1, its end),
    // reading the sound on either side of it as the resampler needs.
    const double end = v.slice ? v.read_end : static_cast<double>(sample.frames());
    const double lo = v.slice ? v.read_lo : -1.0;
    const double declick = static_cast<double>(declick_frames_);
    const double rate = v.rate;
    double position = v.position;
    // Keymaps (issue #196): the zone's gain and pan (1 / 1: exactly as before).
    const float out_l = v.out_l;
    const float out_r = v.out_r;
    // The loop (issue #22): a FWD / REV loop crossfades over its seam and
    // wraps; a P-P voice stops before a frame where it is due to turn
    // (render_voice turns it). In a turn's crossfade the old read is the
    // looped signal too when it was turned inside a FWD / REV loop.
    [[maybe_unused]] const LoopPoints loop = v.loop;
    [[maybe_unused]] const bool pp = Looped && ping_pong(v);
    [[maybe_unused]] const Seam seam = Looped && !pp ? seam_of(loop) : Seam{};
    [[maybe_unused]] const bool old_looped = Turning && Looped && v.turn_looped;
    [[maybe_unused]] const Seam old_seam = old_looped ? seam_of(loop) : Seam{};
    // FM (issue #170): the reads move by the slot's operator output, in
    // frames of the sample (fm_scale), from this voice's place in fm_mod_.
    [[maybe_unused]] const float* fm = nullptr;
    [[maybe_unused]] const double fm_scale = v.fm_scale;
    [[maybe_unused]] const LoopPoints* fm_fold = Looped && !pp ? &loop : nullptr;
    [[maybe_unused]] const LoopPoints* fm_old_fold = old_looped ? &loop : nullptr;
    if constexpr (Fm) {
        fm = fm_mod_ + (v.frames_played - fm_base_[v.layer]);
    }

    bool ended = false;
    std::uint32_t i = 0;
    for (; i < frames; ++i) {
        if constexpr (Looped && !Turning) {
            if (pp && ping_pong_turn_due(v, position, rate)) {
                break;
            }
        }
        const float env = v.envelope.next();
        if (v.envelope.idle()) { // the release or fade landed on 0: this frame is silent
            ended = true;
            break;
        }
        double rp = position; // where the main read reads (FM moves it)
        [[maybe_unused]] double fm_off = 0.0;
        if constexpr (Fm) {
            fm_off = static_cast<double>(fm[i]) * fm_scale;
            rp = fm_read_at(position, fm_off, end, fm_fold);
        }
        // Short fade as the sample runs out, so a sample that does not end
        // at zero doesn't click. `remaining`: output frames left. A looped
        // read fades only when it heads out of the sound past the loop.
        const double distance = rate >= 0.0 ? end - position : position - lo;
        const double remaining = distance * v.inv_abs_rate;
        float gain = env * v.velocity * next_mix(v);
        bool fade_end = true;
        if constexpr (Looped) {
            fade_end = heads_out(position, rate, loop);
        }
        if constexpr (Turning) {
            // The new direction fades in, the old one out, each with its own
            // fade at the end of the sample; a read past either end is 0.
            const float x = turn_gain(v.turn_left);
            float main_gain = 1.0f - x;
            if (fade_end && remaining < declick) {
                main_gain *= static_cast<float>(remaining * inv_declick_);
            }
            const double tp = v.turn_position;
            const double turn_distance = v.turn_rate >= 0.0 ? end - tp : tp - lo;
            const double turn_remaining = turn_distance * v.inv_abs_rate;
            float old_gain = x;
            bool old_fade = true;
            if constexpr (Looped) {
                old_fade = !old_looped || heads_out(tp, v.turn_rate, loop);
            }
            if (old_fade && turn_remaining < declick) {
                old_gain *= static_cast<float>(turn_remaining * inv_declick_);
            }
            const bool main_in = inside(position, lo, end);
            const bool turn_in = inside(tp, lo, end);
            float l = 0.0f;
            float r = 0.0f;
            if (main_in) {
                if constexpr (Looped) {
                    const float w = seam.weight(rp);
                    l += read_seam(resampler, c0, rp, rate, seam, w, m1) * main_gain;
                    if constexpr (Stereo) {
                        r += read_seam(resampler, c1, rp, rate, seam, w) * main_gain;
                    }
                } else {
                    l += read_one(resampler, c0, m1, rp, rate) * main_gain;
                    if constexpr (Stereo) {
                        r += resampler.read(c1, rp, rate) * main_gain;
                    }
                }
            }
            if (turn_in) {
                double tq = tp; // the old read, moved by FM too
                if constexpr (Fm) {
                    tq = fm_read_at(tp, fm_off, end, fm_old_fold);
                }
                if constexpr (Looped) {
                    const float w = old_seam.weight(tq);
                    l += read_seam(resampler, c0, tq, v.turn_rate, old_seam, w, m1) * old_gain;
                    if constexpr (Stereo) {
                        r += read_seam(resampler, c1, tq, v.turn_rate, old_seam, w) * old_gain;
                    }
                } else {
                    l += read_one(resampler, c0, m1, tq, v.turn_rate) * old_gain;
                    if constexpr (Stereo) {
                        r += resampler.read(c1, tq, v.turn_rate) * old_gain;
                    }
                }
            }
            if constexpr (Stereo) {
                left[i] += l * gain * out_l;
                right[i] += r * gain * out_r;
            } else {
                const float s = l * gain;
                left[i] += s * out_l;
                right[i] += s * out_r;
            }
            if constexpr (Looped) {
                v.turn_position = old_looped ? wrap(tp, v.turn_rate, loop) : tp + v.turn_rate;
            } else {
                v.turn_position = tp + v.turn_rate;
            }
            --v.turn_left;
            if (main_in) { // a main read that ran out waits for the crossfade to end
                if constexpr (Looped) {
                    position = pp ? position + rate : wrap(position, rate, loop);
                } else {
                    position += rate;
                }
            }
        } else {
            if (fade_end && remaining < declick) {
                gain *= static_cast<float>(remaining * inv_declick_);
            }
            if constexpr (Looped) {
                const float w = seam.weight(rp);
                if constexpr (Stereo) {
                    float l = 0.0f;
                    float r = 0.0f;
                    read_seam_pair(resampler, c0, c1, rp, rate, seam, w, l, r);
                    left[i] += l * gain * out_l;
                    right[i] += r * gain * out_r;
                } else {
                    const float s = read_seam(resampler, c0, rp, rate, seam, w, m1) * gain;
                    left[i] += s * out_l;
                    right[i] += s * out_r;
                }
                position = pp ? position + rate : wrap(position, rate, loop);
            } else {
                if constexpr (Stereo) {
                    float l = 0.0f;
                    float r = 0.0f;
                    resampler.read_pair(c0, c1, rp, rate, l, r);
                    left[i] += l * gain * out_l;
                    right[i] += r * gain * out_r;
                } else {
                    const float s = read_one(resampler, c0, m1, rp, rate) * gain;
                    left[i] += s * out_l;
                    right[i] += s * out_r;
                }
                position += rate;
            }
            if (position >= end || position <= lo) {
                ended = true;
                ++i;
                break;
            }
        }
    }
    v.position = position;
    v.frames_played += i;
    return {i, ended};
}

template <Resampler R, bool Stereo, bool Looped>
void VoicePool::feed(Voice& v, R& resampler, std::uint32_t frames, std::int64_t played) noexcept
{
    const Sample& sample = *v.sample;
    // CHANNELS (issue #294): a mono shifter is fed L, R or MONO (m1).
    const ChannelReads reads = channel_reads(sample, v.channels);
    const float* c0 = reads.c0;
    const float* c1 = reads.c1;
    const float* m1 = Stereo ? nullptr : reads.sum;
    const double end = static_cast<double>(sample.frames());
    float* f0 = feed_[0].data();
    float* f1 = feed_[1].data();
    // The loop (issue #22), on the shifter's input: as a plain voice's
    // output, with each wrap and P-P turn queued to be heard
    // shifter_lead_ frames later.
    [[maybe_unused]] const LoopPoints loop = v.loop;
    [[maybe_unused]] const bool pp = Looped && ping_pong(v);
    [[maybe_unused]] const Seam seam = Looped && !pp ? seam_of(loop) : Seam{};
    for (std::uint32_t i = 0; i < frames; ++i) {
        if constexpr (Looped) {
            if (pp && v.turn_left == 0 && ping_pong_turn_due(v, v.feed_position, v.feed_rate)) {
                turn(v, played + static_cast<std::int64_t>(i));
            }
        }
        const double rate = v.feed_rate;
        const double position = v.feed_position;
        if (inside(position, end)) {
            if constexpr (Looped) {
                const float w = seam.weight(position);
                f0[i] = read_seam(resampler, c0, position, rate, seam, w, m1);
                if constexpr (Stereo) {
                    f1[i] = read_seam(resampler, c1, position, rate, seam, w);
                }
            } else {
                f0[i] = read_one(resampler, c0, m1, position, rate);
                if constexpr (Stereo) {
                    f1[i] = resampler.read(c1, position, rate);
                }
            }
        } else {
            f0[i] = 0.0f;
            if constexpr (Stereo) {
                f1[i] = 0.0f;
            }
        }
        if (v.turn_left > 0) {
            // A turn (issue #16): the input crossfades from the old direction
            // to the new one, as a plain voice's output does.
            const float x = turn_gain(v.turn_left);
            const double tp = v.turn_position;
            const bool turn_in = inside(tp, end);
            if constexpr (Looped) {
                const Seam old_seam = v.turn_looped ? seam : Seam{};
                const float w = old_seam.weight(tp);
                f0[i] = f0[i] * (1.0f - x) +
                        (turn_in ? read_seam(resampler, c0, tp, v.turn_rate, old_seam, w, m1) * x : 0.0f);
                if constexpr (Stereo) {
                    f1[i] = f1[i] * (1.0f - x) +
                            (turn_in ? read_seam(resampler, c1, tp, v.turn_rate, old_seam, w) * x : 0.0f);
                }
                v.turn_position = v.turn_looped ? wrap(tp, v.turn_rate, loop) : tp + v.turn_rate;
            } else {
                f0[i] = f0[i] * (1.0f - x) + (turn_in ? read_one(resampler, c0, m1, tp, v.turn_rate) * x : 0.0f);
                if constexpr (Stereo) {
                    f1[i] = f1[i] * (1.0f - x) + (turn_in ? resampler.read(c1, tp, v.turn_rate) * x : 0.0f);
                }
                v.turn_position = tp + v.turn_rate;
            }
            --v.turn_left;
        }
        if constexpr (Looped) {
            const double next = position + rate;
            const double wrapped = pp ? next : wrap(position, rate, loop);
            if (wrapped != next) { // the next frame fed is heard there
                push_pending(v, {played + static_cast<std::int64_t>(i) + 1 + shifter_lead_, wrapped, false});
            }
            v.feed_position = wrapped;
        } else {
            v.feed_position = position + rate;
        }
    }
}

template <Resampler R, bool Stereo>
void VoicePool::feed_any(Voice& v, R& resampler, std::uint32_t frames, std::int64_t played) noexcept
{
    if (v.loop.on) {
        feed<R, Stereo, true>(v, resampler, frames, played);
    } else {
        feed<R, Stereo, false>(v, resampler, frames, played);
    }
}

void VoicePool::start_shifter(Voice& v, double start, bool resumed) noexcept
{
    const bool stereo = reads_stereo(*v.sample, v.channels); // issue #294: CHANNELS
    PitchShifter& shifter = stereo ? v.shifter->stereo : v.shifter->mono;
    const bool reverse = v.feed_rate < 0.0;
    const double last = static_cast<double>(v.sample->frames() - 1);
    v.feed_position = resumed ? start : reverse ? last : 0.0;
    v.shifter->turn_head = 0;
    v.shifter->turn_count = 0;
    v.shifter->moves = 0;
    v.shifter->speeds = 0;
    v.shifter->fed_speed = std::fabs(v.feed_rate);
    // The first start_frames() of input are heard from output_latency().
    const std::int64_t played = -static_cast<std::int64_t>(shifter.start_frames());
    // RESUME (issue #26): the path is the input, from the note's tape time
    // at the first frame fed.
    v.path_offset += static_cast<double>(shifter.start_frames());
    record(v, played);
    switch (v.resampler) {
    case ResamplerKind::linear:
        if (stereo) {
            feed_any<LinearResampler, true>(v, v.linear, shifter.start_frames(), played);
        } else {
            feed_any<LinearResampler, false>(v, v.linear, shifter.start_frames(), played);
        }
        break;
    case ResamplerKind::sinc:
        if (stereo) {
            feed_any<SincResampler, true>(v, sinc_, shifter.start_frames(), played);
        } else {
            feed_any<SincResampler, false>(v, sinc_, shifter.start_frames(), played);
        }
        break;
    }
    const float* in[2] = {feed_[0].data(), feed_[1].data()};
    shifter.start(v.shift, in);
    v.shifter->applied = v.shift;
    v.shifter->made = 0; // nothing made yet: output frame 0 is made when it is first heard
    v.shifter->first = 0;
    // The shifted sound begins output_latency() frames after the note on and
    // lasts as long as the sample does: count the duration from there.
    const double latency = static_cast<double>(shifter.output_latency());
    v.position = resumed ? start - latency * v.rate : reverse ? last - latency * v.rate : -latency * v.rate;
}

template <Resampler R, bool Stereo>
void VoicePool::make_shifted(Voice& v, R& resampler, double& position, double& rate) noexcept
{
    ShifterState& state = *v.shifter;
    PitchShifter& shifter = Stereo ? state.stereo : state.mono;
    // The output frame (frames_played) the chunk starts at: the frame being
    // heard, or ahead of it while FM reads around it (issue #170).
    const std::int64_t at = state.made;
    // The input turns, takes a moved loop, or comes back into it, at a chunk
    // boundary (issues #16, #22).
    v.position = position; // a full queue applies its oldest entry to these
    v.rate = rate;
    // VARI (issue #296): input fed at another speed is heard at it when it
    // comes out.
    if (const double speed = std::fabs(v.feed_rate); speed != state.fed_speed) {
        state.fed_speed = speed;
        push_pending(v, {at + shifter_lead_, speed, false, true});
    }
    if (path_behind(v) && at >= v.path_next) {
        record(v, at);
    }
    adopt_loop(v, v.feed_position, v.feed_rate, at);
    if (v.path != nullptr && path_mode_of(v) != v.path_mode) {
        record(v, at); // RESUME: into or out of P-P
    }
    if (wants_turn(v)) {
        turn(v, at);
    } else {
        loop_step(v, at);
    }
    feed_any<R, Stereo>(v, resampler, shifter_chunk, at);
    position = v.position;
    rate = v.rate;
    // GLIDE (ADR 0205): the chunk's shift along the slide, at its first frame.
    const double shift = v.shift + glide_offset(v, at);
    if (shift != state.applied) {
        shifter.set_shift(shift);
        state.applied = shift;
    }
    const auto k = static_cast<std::uint32_t>(at) & ShifterState::ring_mask;
    const float* in[2] = {feed_[0].data(), feed_[1].data()};
    float* out[2] = {state.out[0] + k, state.out[1] + k};
    shifter.process(in, out, shifter_chunk);
    if (k < ShifterState::mirror) { // the ring's first frames again after its end
        for (std::uint32_t c = 0; c < (Stereo ? 2u : 1u); ++c) {
            std::copy_n(state.out[c] + k, shifter_chunk, state.out[c] + ShifterState::ring + k);
        }
    }
    state.made = at + shifter_chunk;
}

template <Resampler R, bool Stereo, bool Fm, bool Xf>
std::uint32_t VoicePool::render_shifted(Voice& v, R& resampler, float* left, float* right,
                                        std::uint32_t frames) noexcept
{
    ShifterState& state = *v.shifter;
    // Issue #293 (ADR 0334): in a landing's crossfade, the plain read (the
    // copy or root a key press would play) at the position heard, equal
    // power against the shifter's output; xf counts it in or out.
    [[maybe_unused]] const float* x0 = nullptr;
    [[maybe_unused]] const float* x1 = nullptr;
    [[maybe_unused]] const float* xm = nullptr; // issue #294: MONO's second channel
    [[maybe_unused]] const bool xf_in = v.landing == Landing::fading_in;
    if constexpr (Xf) {
        const ChannelReads reads = channel_reads(*v.xf_sample, v.channels); // issue #294: CHANNELS
        x0 = reads.c0;
        x1 = reads.c1;
        xm = Stereo ? nullptr : reads.sum;
    }
    const double end = static_cast<double>(v.sample->frames());
    const double declick = static_cast<double>(declick_frames_);
    double rate = v.rate;
    double position = v.position;
    // Before its sound begins a live voice's position is outside the sample.
    const auto sounding_from = static_cast<std::int64_t>(shifter_latency_);
    // FM (issue #170): the output is read around the frame heard, by the
    // slot's operator output in output frames (fm_scale).
    [[maybe_unused]] const float* fm = nullptr;
    if constexpr (Fm) {
        fm = fm_mod_ + (v.frames_played - fm_base_[v.layer]);
    }

    std::uint32_t ended = still_sounding;
    std::uint32_t i = 0;
    for (; i < frames; ++i) {
        const float env = v.envelope.next();
        if (v.envelope.idle()) {
            ended = i;
            break;
        }
        const std::int64_t played = v.frames_played + static_cast<std::int64_t>(i);
        while (state.made <= played) {
            make_shifted<R, Stereo>(v, resampler, position, rate);
        }
        if constexpr (Fm) { // gains a chunk on what is heard per chunk, up to fm_lookahead ahead
            if ((played & (shifter_chunk - 1)) == 0) {
                for (int extra = 0; extra < 2 && state.made < played + fm_lookahead; ++extra) {
                    make_shifted<R, Stereo>(v, resampler, position, rate);
                }
            }
        }
        // Turns and loop wraps fed earlier are heard from this frame on.
        while (state.turn_count > 0 && played == state.turn_at[state.turn_head].at) {
            hear_pending(v, state.turn_at[state.turn_head], position, rate);
            state.turn_head = (state.turn_head + 1) % ShifterState::max_turns;
            --state.turn_count;
        }
        // A looped voice ends by its envelope only (its heard position
        // wraps with the input's, so it takes no end fade either).
        const bool looping = v.loop.on || state.moves > 0;
        const double distance = rate >= 0.0 ? end - position : position + 1.0;
        const double remaining = distance * v.inv_abs_rate;
        float gain = env * v.velocity * next_mix(v);
        if (!looping && remaining < declick) {
            gain *= static_cast<float>(remaining * inv_declick_);
        }
        const auto k = static_cast<std::uint32_t>(played) & ShifterState::ring_mask;
        float l = state.out[0][k];
        [[maybe_unused]] float r = Stereo ? state.out[1][k] : 0.0f;
        if constexpr (Fm) {
            // As far as the ring reaches either side (the same both ways):
            // back to what it still holds (and frame 0), on to what is made.
            const std::int64_t back = played - std::max<std::int64_t>(
                                                   state.made - (ShifterState::ring - ShifterState::mirror),
                                                   state.first + 32);
            const std::int64_t ahead = state.made - 34 - played;
            const double reach = static_cast<double>(std::min(back, ahead));
            // VARI (issue #296): a period is as much shorter as the pitch is higher.
            const double off = static_cast<double>(fm[i]) * v.fm_scale / v.vari;
            if (reach > 0.0 && off != 0.0) {
                const double x = static_cast<double>(played) + std::clamp(off, -reach, reach);
                const double j = std::floor(x);
                const auto base = static_cast<std::uint32_t>(static_cast<std::int64_t>(j) - 31) & ShifterState::ring_mask;
                // 64 contiguous frames from base (the mirror): frame j at base + 31.
                l = resampler.read(state.out[0] + base + 31, x - j, 1.0);
                if constexpr (Stereo) {
                    r = resampler.read(state.out[1] + base + 31, x - j, 1.0);
                }
            }
        }
        if constexpr (Xf) {
            v.xf = xf_in ? v.xf + 1 : v.xf - 1;
            const double a = 0.5 * std::numbers::pi * static_cast<double>(v.xf) * inv_land_;
            const auto plain_gain = static_cast<float>(std::sin(a));
            const auto shifted_gain = static_cast<float>(std::cos(a));
            float pl = 0.0f;
            [[maybe_unused]] float pr = 0.0f;
            if (inside(position, end)) {
                const LoopPoints& loop = v.loop;
                const bool fold = loop.on && !ping_pong(v);
                double rp = position;
                if constexpr (Fm) {
                    rp = fm_read_at(position, static_cast<double>(fm[i]) * v.xf_fm_scale, end,
                                    fold ? &loop : nullptr);
                }
                const Seam seam = fold ? seam_of(loop) : Seam{};
                const float w = seam.weight(rp);
                pl = read_seam(resampler, x0, rp, rate, seam, w, xm);
                if constexpr (Stereo) {
                    pr = read_seam(resampler, x1, rp, rate, seam, w);
                }
            }
            l = l * shifted_gain + pl * plain_gain;
            if constexpr (Stereo) {
                r = r * shifted_gain + pr * plain_gain;
            }
        }
        if constexpr (Stereo) {
            left[i] += l * gain * v.out_l; // issue #196: a keymap zone's gain and pan
            right[i] += r * gain * v.out_r;
        } else {
            const float s = l * gain;
            left[i] += s * v.out_l;
            right[i] += s * v.out_r;
        }
        position += rate;
        if (!looping && played >= sounding_from && (position >= end || position <= -1.0)) {
            ended = i + 1;
            ++i;
            break;
        }
    }
    v.position = position;
    v.rate = rate;
    v.frames_played += i;
    return ended;
}

template <Resampler R, bool Stereo>
std::uint32_t VoicePool::render_plain_any(Voice& v, R& resampler, float* left, float* right,
                                          std::uint32_t frames) noexcept
{
    return fm_mod_ != nullptr ? render_plain_voice<R, Stereo, true>(v, resampler, left, right, frames)
                              : render_plain_voice<R, Stereo, false>(v, resampler, left, right, frames);
}

template <Resampler R, bool Stereo, bool Xf>
std::uint32_t VoicePool::render_shifted_any(Voice& v, R& resampler, float* left, float* right,
                                            std::uint32_t frames) noexcept
{
    return fm_mod_ != nullptr ? render_shifted<R, Stereo, true, Xf>(v, resampler, left, right, frames)
                              : render_shifted<R, Stereo, false, Xf>(v, resampler, left, right, frames);
}

template <Resampler R, bool Stereo, bool Fm>
std::uint32_t VoicePool::render_plain_voice(Voice& v, R& resampler, float* left, float* right,
                                            std::uint32_t frames) noexcept
{
    // A voice whose loop goes on or off mid-render goes on in the other
    // instance (at most a couple of times per render).
    std::uint32_t done = 0;
    while (done < frames) {
        const Rendered r =
            v.loop.on ? render_voice<R, Stereo, true, Fm>(v, resampler, left + done, right + done, frames - done)
                      : render_voice<R, Stereo, false, Fm>(v, resampler, left + done, right + done, frames - done);
        done += r.frames;
        if (r.ended) {
            return done;
        }
    }
    return still_sounding;
}

template <OscWave W, bool Fm, bool Glide>
std::uint32_t VoicePool::render_osc_wave(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    [[maybe_unused]] double step = v.osc_step;
    // GLIDE (ADR 0205): the pitch along the slide at every frame (exact,
    // whatever the render's split), from the note and its zone's offset.
    [[maybe_unused]] const double base = v.osc_note + zones_[v.zone].osc_semitones[v.layer];
    [[maybe_unused]] const double inv_rate = 1.0 / sample_rate_;
    const float level = osc_gain(W) * v.velocity;
    const float* table = osc_blep_table();
    // FM (issue #170): the phase moves by the operator output's change since
    // the last frame (fm_scale: radians to cycles).
    [[maybe_unused]] const float* fm = nullptr;
    [[maybe_unused]] float last = v.fm_last;
    if constexpr (Fm) {
        fm = fm_mod_ + (v.frames_played - fm_base_[v.layer]);
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float env = v.envelope.next();
        if (v.envelope.idle()) { // the release or fade landed on 0: this frame is silent
            v.frames_played += i;
            if constexpr (Fm) {
                v.fm_last = last;
            }
            return i;
        }
        if constexpr (Glide) {
            step = std::min(osc_frequency(base + glide_offset(v, v.frames_played + static_cast<std::int64_t>(i))) *
                                inv_rate * v.vari,
                            osc_max_step);
            v.osc_step = step;
        }
        float raw = 0.0f;
        if constexpr (Fm) {
            const double d = static_cast<double>(fm[i] - last) * v.fm_scale;
            last = fm[i];
            raw = v.osc.template next_pm<W>(table, step, d);
        } else {
            raw = v.osc.template next<W>(table, step);
        }
        const float s = raw * (env * level * next_mix(v));
        left[i] += s;
        right[i] += s;
    }
    if constexpr (Fm) {
        v.fm_last = last;
    }
    v.frames_played += frames;
    return still_sounding;
}

template <OscWave W, bool Glide>
std::uint32_t VoicePool::render_osc_any(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    return fm_mod_ != nullptr ? render_osc_wave<W, true, Glide>(v, left, right, frames)
                              : render_osc_wave<W, false, Glide>(v, left, right, frames);
}

template <bool Glide>
std::uint32_t VoicePool::render_osc_waves(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    switch (v.wave) {
    case OscWave::sine: return render_osc_any<OscWave::sine, Glide>(v, left, right, frames);
    case OscWave::triangle: return render_osc_any<OscWave::triangle, Glide>(v, left, right, frames);
    case OscWave::saw: return render_osc_any<OscWave::saw, Glide>(v, left, right, frames);
    case OscWave::square: return render_osc_any<OscWave::square, Glide>(v, left, right, frames);
    case OscWave::noise: return render_osc_wave<OscWave::noise, false, Glide>(v, left, right, frames); // FM: no effect
    case OscWave::none: break;
    }
    return 0;
}

std::uint32_t VoicePool::render_osc(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    // The pitch: the note plus its zone's OCT and cents now (modulated per
    // sub-block, issue #114), read once per render.
    // Times its VARI (issue #296).
    const double step = osc_frequency(v.osc_note + zones_[v.zone].osc_semitones[v.layer]) / sample_rate_ * v.vari;
    v.osc_step = std::min(step, osc_max_step);
    if (v.glide_len == 0) {
        return render_osc_waves<false>(v, left, right, frames);
    }
    // GLIDE (ADR 0205): frame by frame to the slide's end, then as before.
    const std::int64_t left_frames = v.glide_at + static_cast<std::int64_t>(v.glide_len) - v.frames_played;
    const auto n = static_cast<std::uint32_t>(std::clamp<std::int64_t>(left_frames, 0, frames));
    std::uint32_t done = 0;
    if (n > 0) {
        const std::uint32_t e = render_osc_waves<true>(v, left, right, n);
        if (e != still_sounding) {
            return e;
        }
        done = n;
    }
    if (left_frames > static_cast<std::int64_t>(frames)) {
        return still_sounding; // still sliding
    }
    v.glide_len = 0; // on its note now
    v.osc_step = std::min(step, osc_max_step);
    if (done == frames) {
        return still_sounding;
    }
    const std::uint32_t e = render_osc_waves<false>(v, left + done, right + done, frames - done);
    return e == still_sounding ? e : done + e;
}

std::uint32_t VoicePool::render_voice(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    const Zone& z = zones_[v.zone];
    const Vari& s = z.vari;
    std::uint32_t done = 0;
    while (done < frames) {
        std::uint32_t n = frames - done;
        double vari = s.now;
        const std::int64_t time = v.start_time + v.frames_played;
        const bool piecewise = s.moving || v.pitch_env;
        if (s.moving) {
            vari = vari_at(s, time);
        }
        if (v.pitch_env) { // issue #333: times the pitch envelope's ratio in this piece
            const double ratio = pitch_env_at(z.pitch_env, v.start_time, time);
            if (ratio > 0.0) {
                vari *= ratio;
            } else {
                v.pitch_env = false; // over: VARI alone from here
            }
        }
        if (piecewise) { // to the end of the piece
            n = std::min(n, static_cast<std::uint32_t>((clock_detail::floor_div(time, vari_step) + 1) * vari_step - time));
        }
        if (v.vari != vari) {
            apply_vari(v, vari);
        }
        if (path_behind(v) && v.source != KeySource::live) { // RESUME (a live voice: make_shifted)
            const std::int64_t wait = v.path_next - v.frames_played;
            if (wait <= 0) {
                record(v, v.frames_played);
            } else {
                n = static_cast<std::uint32_t>(std::min<std::int64_t>(n, wait));
            }
        }
        const std::uint32_t e = render_source(v, left + done, right + done, n);
        if (e != still_sounding) {
            return done + e;
        }
        done += n;
    }
    return still_sounding;
}

std::uint32_t VoicePool::render_source(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    if (v.source == KeySource::osc) {
        return render_osc(v, left, right, frames);
    }
    if (v.source == KeySource::speech) {
        return render_speech(v, left, right, frames); // issue #350
    }
    if (v.varispeed && v.glide_len > 0) {
        return render_varispeed_glide(v, left, right, frames); // issue #261
    }
    return render_sample(v, left, right, frames);
}

std::uint32_t VoicePool::render_speech(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    const std::uint32_t e = v.world != no_world ? render_world(v, left, right, frames) // issue #420
                            : v.tuned           ? render_tuned(v, left, right, frames)
                                                : render_robot(v, left, right, frames);
    if (e != still_sounding) {
        return e;
    }
    const WorldReader* w = world_reader(v);
    v.position = w != nullptr ? w->place() : v.speech.shown_position();
    if (v.glide_len > 0 && v.frames_played >= v.glide_at + static_cast<std::int64_t>(v.glide_len)) {
        v.glide_len = 0; // on its note now
    }
    return e;
}

// Issue #351. The speech's own speed; VARI and the pitch envelope move the note sung.
std::uint32_t VoicePool::render_tuned(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    SpeechGrains& grains = grains_of(v);
    const float* fm = fm_mod_ != nullptr ? fm_mod_ + (v.frames_played - fm_base_[v.layer]) : nullptr;
    for (std::uint32_t i = 0; i < frames; ++i) {
        // Counted from the note on, so it doesn't depend on the blocks.
        if (const std::int64_t played = v.frames_played + i; played % SpeechGrains::control_frames == 0) {
            const Zone& z = zones_[v.zone];
            const double note = 60.0 + v.shift + glide_offset(v, played) + z.osc_semitones[v.layer];
            // Issue #413: VIBRATO, DRIFT and SCOOP move the note sung.
            const double moved =
                grains.movement.next(z.speech[v.layer], played, SpeechGrains::control_frames, sample_rate_);
            v.speech.sing(grains, note + moved, v.vari, z.correct[v.layer], sample_rate_);
            // Issue #417: BRIGHT, on the vowels.
            grains.bright.aim(bright_eq_, z.speech[v.layer].bright, v.speech.vowel(), SpeechGrains::control_frames);
            v.fm_scale = v.sample->sample_rate() / (osc_frequency(note) * v.vari * 2.0 * std::numbers::pi);
            grains.blend(z.speech[v.layer].blend, sample_rate_); // issue #422
        }
        const float env = v.speech.done() ? 0.0f : v.envelope.next();
        if (v.speech.done() || v.envelope.idle()) { // said, or released to 0: this frame is silent
            v.envelope.reset();
            v.frames_played += i;
            return i;
        }
        if (v.close_at >= 0 && v.frames_played + i >= v.close_at) { // issue #415
            v.speech.close();
            v.close_at = -1;
        }
        const double offset = fm != nullptr ? static_cast<double>(fm[i]) * v.fm_scale : 0.0;
        // VIBRATO's loudness wobble is the sung voice's: BLEND takes it away with it.
        float moved = grains.movement.gain();
        if (grains.blending()) {
            moved = 1.0f + (moved - 1.0f) * grains.sung_share();
        }
        const float s = grains.bright.run(bright_eq_, v.speech.next_tuned(sinc_, grains, v.unit_rate, offset)) *
                        (env * v.velocity * next_mix(v) * moved);
        left[i] += s;
        right[i] += s;
    }
    v.frames_played += frames;
    return still_sounding;
}

// Issue #352. The same, in the carrier: the other layer's output, or a saw at the note.
std::uint32_t VoicePool::render_robot(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    const Zone& z = zones_[v.zone];
    Vocoder& vocoder = vocoder_of(v);
    const float* carrier = v.carried ? carrier_[0] + (v.frames_played - carrier_from_) : nullptr;
    const float* fm =
        fm_mod_ != nullptr && carrier == nullptr ? fm_mod_ + (v.frames_played - fm_base_[v.layer]) : nullptr;
    const float* table = osc_blep_table();
    float in[Vocoder::control_frames];
    float level[Vocoder::control_frames];
    float fade[Vocoder::control_frames];
    float plain[Vocoder::control_frames];
    float out[Vocoder::control_frames];
    std::uint32_t done = 0;
    while (done < frames) {
        // To the next control, counted from the note on, so it doesn't depend on the blocks.
        const auto into = static_cast<std::uint32_t>(v.frames_played % Vocoder::control_frames);
        if (into == 0) {
            vocoder.control(bank_, v.speech, v.unit_rate, z.speech[v.layer]);
        }
        const bool wants_plain = vocoder.wants_plain();
        const std::uint32_t n = std::min(frames - done, Vocoder::control_frames - into);
        std::uint32_t got = 0;
        for (; got < n; ++got) {
            const float env = v.speech.done() ? 0.0f : v.envelope.next();
            if (v.speech.done() || v.envelope.idle()) { // said, or released to 0: this frame is silent
                break;
            }
            if (carrier != nullptr) {
                in[got] = carrier[done + got];
            } else {
                if (const std::int64_t played = v.frames_played + got; played % SpeechGrains::control_frames == 0) {
                    const double note = 60.0 + v.shift + glide_offset(v, played) + z.osc_semitones[v.layer];
                    v.osc_step = std::min(osc_frequency(note) * v.vari / sample_rate_, osc_max_step);
                }
                if (fm != nullptr) {
                    const float m = fm[done + got];
                    const double d = static_cast<double>(m - v.fm_last) * v.fm_scale;
                    in[got] = v.osc.next_pm<OscWave::saw>(table, v.osc_step, d);
                    v.fm_last = m;
                } else {
                    in[got] = v.osc.next<OscWave::saw>(table, v.osc_step);
                }
            }
            level[got] = env * v.velocity * next_mix(v);
            fade[got] = v.speech.fade();
            if (wants_plain) {
                plain[got] = v.speech.next(sinc_, v.unit_rate);
            } else {
                plain[got] = 0.0f;
                v.speech.pass(v.unit_rate);
            }
        }
        vocoder.process(bank_, in, fade, plain, out, got);
        for (std::uint32_t i = 0; i < got; ++i) {
            const float s = out[i] * level[i];
            left[done + i] += s;
            right[done + i] += s;
        }
        v.frames_played += got;
        done += got;
        if (got < n) {
            v.envelope.reset();
            return done;
        }
    }
    return still_sounding;
}

std::uint32_t VoicePool::render_varispeed_glide(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    std::uint32_t done = 0;
    while (done < frames && v.glide_len > 0) {
        const std::int64_t into = v.frames_played - v.glide_at;
        if (into >= static_cast<std::int64_t>(v.glide_len)) {
            v.glide_len = 0; // on its note now
            break;
        }
        // To the next step (or the slide's end), at the slide's rate at the
        // step's first frame.
        const std::int64_t step = varispeed_glide_step - into % varispeed_glide_step;
        const std::int64_t left_frames = static_cast<std::int64_t>(v.glide_len) - into;
        const auto n = static_cast<std::uint32_t>(
            std::min<std::int64_t>({step, left_frames, static_cast<std::int64_t>(frames - done)}));
        set_varispeed_rate(v, glide_offset(v, v.frames_played - (into % varispeed_glide_step))); // the step's first frame
        const std::uint32_t e = render_sample(v, left + done, right + done, n);
        if (e != still_sounding) {
            return done + e;
        }
        done += n;
    }
    if (v.glide_len > 0 && v.frames_played - v.glide_at >= static_cast<std::int64_t>(v.glide_len)) {
        v.glide_len = 0;
    }
    if (v.glide_len == 0) {
        set_varispeed_rate(v, 0.0);
    }
    if (done == frames) {
        return still_sounding;
    }
    const std::uint32_t e = render_sample(v, left + done, right + done, frames - done);
    return e == still_sounding ? still_sounding : done + e;
}

std::uint32_t VoicePool::render_sample(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    if (v.source == KeySource::live) { // a live voice takes a moved loop at its next chunk
        return v.landing == Landing::none ? render_live(v, left, right, frames, false)
                                          : render_landing(v, left, right, frames); // issue #293
    }
    const bool stereo = reads_stereo(*v.sample, v.channels); // issue #294: CHANNELS
    switch (v.resampler) {
    case ResamplerKind::linear:
        return stereo ? render_plain_any<LinearResampler, true>(v, v.linear, left, right, frames)
                      : render_plain_any<LinearResampler, false>(v, v.linear, left, right, frames);
    case ResamplerKind::sinc:
        return stereo ? render_plain_any<SincResampler, true>(v, sinc_, left, right, frames)
                      : render_plain_any<SincResampler, false>(v, sinc_, left, right, frames);
    }
    return 0;
}

std::uint32_t VoicePool::render_layer(Voice& v, float* left, float* right, std::uint32_t frames,
                                     bool& tape_counted) noexcept
{
    if (v.fade_in_left == 0) {
        return render_tape(v, left, right, frames, tape_counted);
    }
    // RESUME (issue #26): a start part-way in fades in linearly over
    // declick_frames_ from fade_in_from (a live voice: when its sound
    // begins). Those frames render into scratch and are scaled as added.
    std::uint32_t done = 0;
    const auto before =
        static_cast<std::uint32_t>(std::clamp<std::int64_t>(v.fade_in_from - v.frames_played, 0, frames));
    if (before > 0) {
        const std::uint32_t e = render_tape(v, left, right, before, tape_counted);
        if (e != still_sounding) {
            return e;
        }
        done = before;
    }
    if (done < frames) {
        const std::uint32_t n = std::min(frames - done, v.fade_in_left);
        float* s0 = fade_in_[0].data();
        float* s1 = fade_in_[1].data();
        std::fill(s0, s0 + n, 0.0f);
        std::fill(s1, s1 + n, 0.0f);
        const std::uint32_t first = declick_frames_ - v.fade_in_left;
        const std::uint32_t e = render_tape(v, s0, s1, n, tape_counted);
        const std::uint32_t got = e == still_sounding ? n : e;
        for (std::uint32_t i = 0; i < got; ++i) {
            const float g = static_cast<float>(static_cast<double>(first + i + 1) * inv_declick_);
            left[done + i] += s0[i] * g;
            right[done + i] += s1[i] * g;
        }
        v.fade_in_left -= n;
        if (e != still_sounding) {
            return done + e;
        }
        done += n;
    }
    if (done < frames) {
        const std::uint32_t e = render_tape(v, left + done, right + done, frames - done, tape_counted);
        return e == still_sounding ? still_sounding : done + e;
    }
    return still_sounding;
}

std::uint32_t VoicePool::render_tape(Voice& v, float* left, float* right, std::uint32_t frames,
                                     bool& tape_counted) noexcept
{
    std::uint32_t ended = still_sounding;
    const std::int64_t fade_at = v.tape_end - static_cast<std::int64_t>(v.tape_fade);
    if (v.tape_fade > 0 && v.frames_played + static_cast<std::int64_t>(frames) > fade_at) {
        // The tape runs out (issue #23): render up to the fade, then fade
        // out (whatever the envelope is doing) to end at the tape's end.
        const auto before = static_cast<std::uint32_t>(std::max<std::int64_t>(0, fade_at - v.frames_played));
        if (before > 0) {
            ended = render_voice(v, left, right, before);
        }
        if (ended == still_sounding) {
            const std::uint32_t fade = v.tape_fade;
            v.tape_fade = 0; // fading: once
            if (!tape_counted) { // one tape end per note, not per layer
                ++tape_ends_;
                tape_counted = true;
            }
            v.envelope.fade(fade);
            if (v.envelope.idle()) {
                ended = before;
            } else if (before < frames) {
                const std::uint32_t rest = render_voice(v, left + before, right + before, frames - before);
                ended = rest == still_sounding ? still_sounding : before + rest;
            }
        }
    } else {
        ended = render_voice(v, left, right, frames);
    }
    return ended;
}

bool VoicePool::render_pair(std::size_t s, float* left, float* right, std::uint32_t frames, bool& tape_counted,
                            std::uint32_t& ended) noexcept
{
    if (slots_array_[s].carried && !slots_array_[s].envelope.idle()) { // issue #352
        return render_carried(slots_array_[s], b_array_[s], left, right, frames, tape_counted, ended);
    }
    if (b_array_[s].carried && !b_array_[s].envelope.idle()) {
        return render_carried(b_array_[s], slots_array_[s], left, right, frames, tape_counted, ended);
    }
    bool sounding = false;
    for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
        Voice& v = layers[s];
        if (v.envelope.idle()) {
            continue;
        }
        const std::uint32_t e = render_layer(v, left, right, frames, tape_counted);
        if (e == still_sounding) {
            sounding = true;
        } else {
            free_slot(v);
            ended = std::max(ended, e);
        }
    }
    return sounding;
}

bool VoicePool::render_carried(Voice& speech, Voice& carrier, float* left, float* right, std::uint32_t frames,
                               bool& tape_counted, std::uint32_t& ended) noexcept
{
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t n = std::min(frames - done, carrier_chunk);
        float* l = carrier_[0];
        float* r = carrier_[1];
        std::fill(l, l + n, 0.0f);
        std::fill(r, r + n, 0.0f);
        if (!carrier.envelope.idle()) {
            if (render_layer(carrier, l, r, n, tape_counted) != still_sounding) {
                free_slot(carrier); // its end, or its tape's: silence from here
            }
            for (std::uint32_t i = 0; i < n; ++i) {
                l[i] = 0.5f * (l[i] + r[i]);
            }
        }
        carrier_from_ = speech.frames_played;
        const std::uint32_t e = render_layer(speech, left + done, right + done, n, tape_counted);
        if (e != still_sounding) {
            free_slot(speech);
            if (!carrier.envelope.idle()) {
                free_slot(carrier);
            }
            ended = done + e;
            return false;
        }
        done += n;
    }
    return true;
}

void VoicePool::end_carrier(std::size_t slot) noexcept
{
    Voice& a = slots_array_[slot];
    Voice& b = b_array_[slot];
    if (a.carrier && b.envelope.idle()) {
        free_slot(a);
    }
    if (b.carrier && a.envelope.idle()) {
        free_slot(b);
    }
}

void VoicePool::render_tail(std::size_t s, float* left, float* right, std::uint32_t frames) noexcept
{
    VoiceFilter& filter = filters_[s];
    if (frames == 0 || filter.tail_left() == 0) {
        return;
    }
    if (filter_stereo_[s]) {
        filter.tail<true>(left, right, frames);
    } else {
        filter.tail<false>(left, right, frames);
    }
}

bool VoicePool::render_filtered(std::size_t s, float* left, float* right, std::uint32_t frames, bool& tape_counted,
                                std::uint32_t& ended) noexcept
{
    VoiceFilter& filter = filters_[s];
    const bool stereo = filter_stereo_[s];
    float* l = filter_scratch_[0];
    float* r = filter_scratch_[1];
    std::uint32_t done = 0;
    while (done < frames) {
        if (filter.left() == 0) {
            const FilterTargets& t = zones_[slots_array_[s].zone].filter_targets;
            filter.begin_chunk(t, filter_level(s), filter_note(s, t)); // issue #440: KEY reads the note's pitch now
            if (!filter.active()) { // turned off and back at the input: the rest unfiltered
                if (!filter_envs_[s].envelope.idle()) {
                    filter_envs_[s].behind += frames - done;
                }
                std::uint32_t e = 0;
                const bool sounding = render_pair(s, left + done, right + done, frames - done, tape_counted, e);
                ended = done + e;
                return sounding;
            }
        }
        const std::uint32_t n = std::min(frames - done, filter.left());
        std::fill(l, l + n, 0.0f);
        std::fill(r, r + n, 0.0f);
        std::uint32_t e = 0;
        const bool sounding = render_pair(s, l, r, n, tape_counted, e);
        const std::uint32_t got = sounding ? n : e;
        AmpEnvelope& envelope = filter_envs_[s].envelope; // ADR 0174: frame by frame, as the layers'
        if (!envelope.idle()) {
            for (std::uint32_t i = 0; i < n; ++i) {
                envelope.next();
            }
        }
        if (stereo) {
            filter.process<true>(l, r, got);
            for (std::uint32_t i = 0; i < got; ++i) {
                left[done + i] += l[i];
                right[done + i] += r[i];
            }
        } else { // every layer is mono: left and right are the same
            filter.process<false>(l, r, got);
            for (std::uint32_t i = 0; i < got; ++i) {
                left[done + i] += l[i];
                right[done + i] += l[i];
            }
        }
        if (!sounding) {
            ended = done + e;
            return false;
        }
        done += n;
    }
    return true;
}

bool VoicePool::render_slot(std::size_t s, const Zone& z, float* left, float* right, std::uint32_t frames,
                            bool& tape_counted, std::uint32_t& ended) noexcept
{
    Voice& a = slots_array_[s];
    Voice& b = b_array_[s];
    if (!a.envelope.idle() && !a.carrier) {
        a.envelope.retime(z.envelope_times);
    }
    if (!b.envelope.idle() && !b.carrier) {
        b.envelope.retime(z.envelope_times);
    }
    FilterEnvelope& fe = filter_envs_[s]; // ADR 0174: retimed as the layers are
    if (!fe.envelope.idle() && !(fe.envelope.current_times() == z.filter_targets.envelope)) {
        filter_envelope(s).retime(z.filter_targets.envelope);
    }
    FmVoice& fm = fm_[s]; // issue #170: retimed as the layers are
    if (!fm.envelope.idle() && !(fm.envelope.current_times() == z.fm_targets.envelope)) {
        fm_envelope(s).retime(z.fm_targets.envelope);
    }
    VoiceFilter& filter = filters_[s];
    if (z.filter_targets.on && !filter.active()) { // turned on under the note: wakes from the input
        filter.wake(z.filter_targets, filter_level(s), filter_note(s, z.filter_targets));
    }
    if (!fm_engaged(s, z)) { // FM off: its envelope and operator catch up when needed
        fm.behind += frames;
        return render_body(s, left, right, frames, tape_counted, ended);
    }
    // FM: in pieces, the operator's output for each first.
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t n = std::min(frames - done, fm_chunk);
        fm_run(s, z, n);
        std::uint32_t e = 0;
        const bool sounding = render_body(s, left + done, right + done, n, tape_counted, e);
        fm_mod_ = nullptr;
        if (!sounding) {
            ended = done + e;
            return false;
        }
        done += n;
    }
    return true;
}

bool VoicePool::render_body(std::size_t s, float* left, float* right, std::uint32_t frames, bool& tape_counted,
                            std::uint32_t& ended) noexcept
{
    if (filters_[s].active()) {
        return render_filtered(s, left, right, frames, tape_counted, ended);
    }
    FilterEnvelope& fe = filter_envs_[s];
    if (!fe.envelope.idle()) { // not heard: it catches up when needed
        fe.behind += frames;
    }
    return render_pair(s, left, right, frames, tape_counted, ended);
}

void VoicePool::render(float* left, float* right, std::uint32_t frames, std::int64_t start) noexcept
{
    for (std::size_t z = 0; z < zone_count_; ++z) {
        single_out_[z] = left;
        single_out_[zone_count_ + z] = right;
    }
    render(single_out_.get(), single_out_.get() + zone_count_, frames, start);
}

void VoicePool::render(float* const* lefts, float* const* rights, std::uint32_t frames, std::int64_t start) noexcept
{
    finished_count_ = 0;
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t n = prepare_vari(start + done, frames - done); // issue #296
        render_span(lefts, rights, done, n, start + done);
        done += n;
    }
}

void VoicePool::render_span(float* const* lefts, float* const* rights, std::uint32_t offset, std::uint32_t frames,
                            std::int64_t start) noexcept
{
    // GLIDE (ADR 0205): voices waiting to move onto a live shifter move at
    // the window boundaries with room: render in pieces up to each while
    // any wait (the same frames however the render is split).
    std::uint32_t done = 0;
    while (live_pending_ > 0 && done < frames) {
        const std::int64_t at = start + done;
        for (std::size_t s = 0; s < voices_ && live_pending_ > 0; ++s) {
            for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
                if (layers[s].live_pending) {
                    (void)try_to_live(layers[s], at);
                }
            }
        }
        const std::int64_t boundary = (at / live_window + 1) * live_window;
        const auto n = live_pending_ > 0 ? static_cast<std::uint32_t>(std::min<std::int64_t>(frames - done, boundary - at))
                                         : frames - done;
        render_part(lefts, rights, offset + done, n, at);
        done += n;
    }
    if (done < frames) {
        render_part(lefts, rights, offset + done, frames - done, start + done);
    }
}

void VoicePool::render_part(float* const* lefts, float* const* rights, std::uint32_t offset, std::uint32_t frames,
                            std::int64_t start) noexcept
{
    for (std::size_t s = 0; s < slots_; ++s) {
        Voice& a = slots_array_[s];
        Voice& b = b_array_[s];
        const bool a_on = !a.envelope.idle();
        const bool b_on = !b.envelope.idle();
        // Issue #41: the slot's zone is its track; the voice adds into that
        // track's bus. The zone stays with the slot after its note ends, so
        // a ringing filter tail goes to the same bus.
        const std::size_t zi = a.zone;
        float* left = lefts[zi] + offset;
        float* right = rights[zi] + offset;
        if (!a_on && !b_on) {
            if (frames > 0 && filters_[s].tail_left() > 0) {
                zone_touched_[zi] = true;
                render_tail(s, left, right, frames); // a filter still ringing out (issue #24)
            }
            continue;
        }
        zone_touched_[zi] = true;
        // The pair ends with its last layer (issue #17). Both layers of a
        // note reach its tape's end at the same frame, so in the same block.
        Zone& z = zones_[a.zone]; // both layers are in the slot's zone (issue #29)
        bool tape_counted = false;
        std::uint32_t ended = 0;
        bool sounding = true;
        if (z.mod == nullptr) {
            sounding = render_slot(s, z, left, right, frames, tape_counted, ended);
        } else { // issue #114: sub-block by sub-block, at each one's values
            std::uint32_t done = 0;
            while (done < frames) {
                const std::uint32_t n =
                    std::min(frames - done, apply_modulation(z, start + done, filters_[s].active()));
                if (a.fresh) {
                    restart_fresh(s, z);
                    a.fresh = false;
                }
                std::uint32_t e = 0;
                if (!render_slot(s, z, left + done, right + done, n, tape_counted, e)) {
                    sounding = false;
                    ended = done + e;
                    break;
                }
                done += n;
            }
        }
        a.fresh = false;
        VoiceFilter& filter = filters_[s];
        if (!sounding) { // the filter rings out from the note's end
            filter.begin_tail(declick_frames_);
            render_tail(s, left + ended, right + ended, frames - ended);
        }
        if (sounding || s >= voices_) {
            continue;
        }
        --active_;
        // Keep finished_ sorted ascending (insertion; at most voices_ entries).
        const std::int64_t t = start + ended;
        std::size_t j = finished_count_++;
        while (j > 0 && finished_[j - 1] > t) {
            finished_[j] = finished_[j - 1];
            --j;
        }
        finished_[j] = t;
    }
    // Issue #417: each zone's BREATH, into its bus.
    for (std::size_t zi = 0; zi < zone_count_; ++zi) {
        SpeechBreath& b = zones_[zi].breath;
        if (b.active() && b.render(breath_filters_, lefts[zi] + offset, rights[zi] + offset, frames, start)) {
            zone_touched_[zi] = true;
        }
    }
}

} // namespace pun::engine
