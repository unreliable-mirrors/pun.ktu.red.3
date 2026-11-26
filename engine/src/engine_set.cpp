// SETS (issues #135, #136, ADR 0166): capture and restore a set's state, and
// the change counter behind the unsaved dot. Control thread only; the audio
// thread does no work for any of it.

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pun::engine {

namespace {

// `v` in [lo, hi]; NaN and infinities become `fallback`.
double finite_clamp(double v, double lo, double hi, double fallback) noexcept
{
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

float finite_clamp(float v, float lo, float hi, float fallback) noexcept
{
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

void clamp_sound(SetSound& s) noexcept
{
    const SetSound defaults;
    if (s.audio == nullptr) {
        s.shaped = false;
    }
    if (!s.shaped) {
        s.root_by_hand = false;
    }
    if (!s.root_by_hand) {
        s.hand_pitch = defaults.hand_pitch;
        s.hand_semitones = defaults.hand_semitones;
    }

    SoundShape& sh = s.shape;
    const SoundShape d;
    sh.start = std::max<std::int64_t>(sh.start, 0);
    sh.end = std::max<std::int64_t>(sh.end, -1);
    if (sh.mode != TimeMode::speed && sh.mode != TimeMode::bars && sh.mode != TimeMode::seconds) {
        sh.mode = d.mode;
    }
    sh.speed = finite_clamp(sh.speed, SoundShape::min_speed, SoundShape::max_speed, d.speed);
    // A duration is positive; read_shape() plays a non-positive one at speed 1.
    sh.bars = finite_clamp(sh.bars, 0.0, 1.0e6, d.bars);
    sh.seconds = finite_clamp(sh.seconds, 0.0, 1.0e6, d.seconds);
    sh.tempo_bpm = finite_clamp(sh.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm, d.tempo_bpm);
    sh.beats_per_bar = std::clamp(sh.beats_per_bar, set_beats_per_bar_min, set_beats_per_bar_max);

    ZoneLoop& l = s.loop;
    l.start = std::max<std::int64_t>(l.start, 0);
    l.end = std::max<std::int64_t>(l.end, -1);
    l.crossfade_ms = finite_clamp(l.crossfade_ms, 0.0, ZoneLoop::max_crossfade_ms, ZoneLoop::default_crossfade_ms);

    s.root_key = std::min<std::uint8_t>(s.root_key, 127);
    s.fine_tune_cents = finite_clamp(s.fine_tune_cents, -set_fine_tune_max_cents, set_fine_tune_max_cents, 0.0);
    s.hand_pitch = finite_clamp(s.hand_pitch, 0.0, 127.0, defaults.hand_pitch);
    const double max_st = 12.0 * std::log2(SoundShape::max_speed);
    s.hand_semitones = finite_clamp(s.hand_semitones, -max_st, max_st, 0.0);
}

void set_sound_fields(SetSound& d, const std::shared_ptr<const Sample>& sample,
                      const std::shared_ptr<const Sample>& source, const SoundShape& shape, const ZoneLoop& loop,
                      std::uint8_t root_key, double fine_tune_cents)
{
    d.shaped = source != nullptr;
    d.audio = d.shaped ? source : sample;
    d.shape = shape;
    d.loop = loop;
    d.root_key = root_key;
    d.fine_tune_cents = fine_tune_cents;
}

} // namespace

bool same_audio(const std::shared_ptr<const Sample>& a, const std::shared_ptr<const Sample>& b) noexcept
{
    if (a == b) {
        return true;
    }
    if (a == nullptr || b == nullptr || a->sample_rate() != b->sample_rate() || a->frames() != b->frames() ||
        a->channel_count() != b->channel_count()) {
        return false;
    }
    const auto bytes = static_cast<std::size_t>(a->frames()) * sizeof(float);
    for (std::uint32_t c = 0; c < a->channel_count(); ++c) {
        if (std::memcmp(a->channel(c), b->channel(c), bytes) != 0) {
            return false;
        }
    }
    return true;
}

void clamp_set_track(SetTrack& t) noexcept
{
    clamp_sound(t.a);
    clamp_sound(t.b);

    AmpEnvelopeSettings& e = t.amp;
    const AmpEnvelopeSettings de;
    e.attack_seconds = finite_clamp(e.attack_seconds, 0.0, AmpEnvelopeSettings::max_seconds, de.attack_seconds);
    e.decay_seconds = finite_clamp(e.decay_seconds, 0.0, AmpEnvelopeSettings::max_seconds, de.decay_seconds);
    e.sustain_level = finite_clamp(e.sustain_level, 0.0f, 1.0f, de.sustain_level);
    e.release_seconds = finite_clamp(e.release_seconds, 0.0, AmpEnvelopeSettings::max_seconds, de.release_seconds);

    FilterSettings& f = t.filter;
    const FilterSettings df;
    if (f.type != FilterType::off && f.type != FilterType::low_pass && f.type != FilterType::high_pass &&
        f.type != FilterType::band_pass) {
        f.type = df.type;
    }
    f.cutoff_hz = finite_clamp(f.cutoff_hz, FilterSettings::min_cutoff_hz, FilterSettings::max_cutoff_hz, df.cutoff_hz);
    f.resonance = finite_clamp(f.resonance, 0.0f, 1.0f, df.resonance);
    f.env_octaves =
        finite_clamp(f.env_octaves, -FilterSettings::max_env_octaves, FilterSettings::max_env_octaves, df.env_octaves);

    if (t.resampler != ResamplerKind::linear && t.resampler != ResamplerKind::sinc) {
        t.resampler = ResamplerKind::sinc;
    }
    if (t.direction != PlayDirection::forward && t.direction != PlayDirection::reverse &&
        t.direction != PlayDirection::ping_pong) {
        t.direction = PlayDirection::forward;
    }
    TapeLength& tape = t.tape;
    const TapeLength dt;
    tape.length_seconds = finite_clamp(tape.length_seconds, 0.0, TapeLength::max_length_seconds, dt.length_seconds);
    tape.rewind_seconds = finite_clamp(tape.rewind_seconds, 0.0, TapeLength::max_rewind_seconds, dt.rewind_seconds);
    if (tape.mode != TapeMode::restart && tape.mode != TapeMode::resume) {
        tape.mode = dt.mode;
    }
    t.b_offset_semitones = std::clamp(t.b_offset_semitones, -SamplerZone::max_b_offset, SamplerZone::max_b_offset);
    t.balance = finite_clamp(t.balance, 0.0f, 1.0f, 0.5f);
}

void clamp_set_state(SetState& state) noexcept
{
    SetTransport& t = state.transport;
    t.tempo_bpm = std::isnan(t.tempo_bpm) ? SetTransport{}.tempo_bpm
                                          : std::clamp(t.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm);
    t.beats_per_bar = std::clamp(t.beats_per_bar, set_beats_per_bar_min, set_beats_per_bar_max);
    const std::uint32_t unit = std::clamp(t.beat_unit, set_beat_unit_min, set_beat_unit_max);
    std::uint32_t pow2 = 1;
    while (pow2 * 2 <= unit) {
        pow2 *= 2;
    }
    t.beat_unit = pow2;

    if (state.tracks.size() > set_tracks_max) {
        state.tracks.resize(set_tracks_max); // shrinking: no allocation
    }
    for (SetTrack& track : state.tracks) {
        clamp_set_track(track);
    }
}

SamplerZone zone_of(const SetTrack& t)
{
    SamplerZone z;
    // A shaped sound's sample is its source as well, as for a kept take: the
    // engine renders the playable sound from it.
    z.sample = t.a.audio;
    z.source = t.a.shaped ? t.a.audio : nullptr;
    z.shape = t.a.shape;
    z.loop = t.a.loop;
    z.root_key = t.a.root_key;
    z.fine_tune_cents = t.a.fine_tune_cents;
    z.b.sample = t.b.audio;
    z.b.source = t.b.shaped ? t.b.audio : nullptr;
    z.b.shape = t.b.shape;
    z.b.loop = t.b.loop;
    z.b.root_key = t.b.root_key;
    z.b.fine_tune_cents = t.b.fine_tune_cents;
    z.amp = t.amp;
    z.filter = t.filter;
    z.resampler = t.resampler;
    z.may_play_uncached = t.may_play_uncached;
    z.direction = t.direction;
    z.tape = t.tape;
    z.b_offset_semitones = t.b_offset_semitones;
    z.balance = t.balance;
    return z;
}

SetTrack set_track_of(const SamplerZone& z)
{
    SetTrack t;
    set_sound_fields(t.a, z.sample, z.source, z.shape, z.loop, z.root_key, z.fine_tune_cents);
    set_sound_fields(t.b, z.b.sample, z.b.source, z.b.shape, z.b.loop, z.b.root_key, z.b.fine_tune_cents);
    t.amp = z.amp;
    t.filter = z.filter;
    t.resampler = z.resampler;
    t.may_play_uncached = z.may_play_uncached;
    t.direction = z.direction;
    t.tape = z.tape;
    t.b_offset_semitones = z.b_offset_semitones;
    t.balance = z.balance;
    return t;
}

void Engine::note_set_command(const Command& command) noexcept
{
    if (command.type == CommandType::set_tempo) {
        const double bpm = command.payload.set_tempo.bpm;
        // The clock refuses what it cannot follow (and NaN): no change then.
        if (bpm >= InternalClock::min_tempo_bpm && bpm <= InternalClock::max_tempo_bpm && bpm != set_tempo_bpm_) {
            set_tempo_bpm_ = bpm;
            bump_set_revision();
        }
    }
}

SetTrack Engine::track_set_locked(const Instrument& in) const
{
    if (!in.given_set) {
        return SetTrack{};
    }
    SetTrack t = set_track_of(in.given.zone);
    for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
        const SoundState& s = in.sounds[index(sound)];
        SetSound& d = sound == SoundSlot::b ? t.b : t.a;
        if (d.shaped && s.by_hand) {
            d.root_by_hand = true;
            d.hand_pitch = s.hand_pitch;
            d.hand_semitones = s.hand_semitones;
        }
    }
    return t;
}

void Engine::note_track_change_locked(const Instrument& in, const SetTrack& before)
{
    if (!(track_set_locked(in) == before)) {
        bump_set_revision();
    }
}

void Engine::restore_track_locked(Instrument& in, const SetTrack& track)
{
    const SetTrack before = track_set_locked(in);
    // The zone as any publish: shaping, key detection and the pitch caches
    // start over for new sounds, on their own threads.
    publish_zone_locked(in, zone_of(track));
    for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
        SoundState& s = in.sounds[index(sound)];
        const SetSound& d = sound == SoundSlot::b ? track.b : track.a;
        const bool by_hand = d.root_by_hand && keyed_locked(in, sound);
        if (s.by_hand == by_hand && (!by_hand || (s.hand_pitch == d.hand_pitch && s.hand_semitones == d.hand_semitones))) {
            continue;
        }
        s.by_hand = by_hand;
        if (by_hand) {
            s.hand_pitch = d.hand_pitch;
            s.hand_semitones = d.hand_semitones;
        }
        // Published now if the sound plays already, else with its render.
        republish_root_locked(in, sound);
    }
    note_track_change_locked(in, before);
}

SetState Engine::capture_set() const
{
    SetState state;
    state.transport.tempo_bpm = set_tempo_bpm_;
    state.transport.beats_per_bar = beats_per_bar();
    state.transport.beat_unit = 4; // the engine is 4/4 only for now
    {
        std::lock_guard lock(shape_mutex_);
        state.tracks.reserve(track_count_);
        for (std::size_t i = 0; i < track_count_; ++i) {
            state.tracks.push_back(track_set_locked(instrument(i)));
        }
    }
    while (!state.tracks.empty() && state.tracks.back().empty()) {
        state.tracks.pop_back();
    }
    return state;
}

bool Engine::restore_set(const SetState& state)
{
    SetState s = state;
    clamp_set_state(s);
    bool ok = true;
    if (s.transport.tempo_bpm != set_tempo_bpm_) {
        ok = push_command(Command::make_set_tempo(s.transport.tempo_bpm)) && ok;
    }
    // The metre: kept in the set, not applied (the clock is 4/4 only).

    // Each track's instrument, through the publish path. A track the set
    // leaves out is emptied; one that already holds what the set holds is
    // left alone (nothing is published for it).
    const SetTrack empty_track{};
    std::lock_guard lock(shape_mutex_);
    for (std::size_t i = 0; i < track_count_; ++i) {
        const SetTrack& want = i < s.tracks.size() ? s.tracks[i] : empty_track;
        Instrument& in = instrument(i);
        if (track_set_locked(in) == want) {
            continue;
        }
        restore_track_locked(in, want);
    }
    return ok;
}

} // namespace pun::engine
