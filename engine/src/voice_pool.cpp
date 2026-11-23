#include <pun/engine/voice_pool.hpp>

#include <pun/engine/pitch_cache.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

VoicePool::VoicePool(std::size_t voices, std::size_t fade_slots, std::size_t live_shifters,
                     const PitchShifterSettings& shifter)
    : sinc_table_(std::make_unique<const SincTable>()),
      sinc_(*sinc_table_),
      voices_(std::max<std::size_t>(voices, 1)),
      slots_(std::max<std::size_t>(voices, 1) + fade_slots),
      live_shifters_(live_shifters),
      shifter_settings_(shifter)
{
    slots_array_ = std::make_unique<Voice[]>(slots_);
    finished_ = std::make_unique<std::int64_t[]>(voices_);
    shifter_states_ = std::make_unique<ShifterState[]>(std::max<std::size_t>(live_shifters_, 1));
    free_shifters_ = std::make_unique<ShifterState*[]>(std::max<std::size_t>(live_shifters_, 1));
    reset();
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
            start_frames = std::max({start_frames, s.mono.start_frames(), s.stereo.start_frames()});
        }
        for (std::vector<float>& f : feed_) {
            f.assign(start_frames, 0.0f);
        }
        shifter_latency_ = shifter_states_[0].mono.output_latency();
        shifter_lead_ = shifter_states_[0].mono.start_frames() + shifter_latency_;
        shifter_rate_ = sample_rate;
    }
    sample_rate_ = sample_rate;
    declick_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(sample_rate * 0.001)));
    inv_declick_ = 1.0 / static_cast<double>(declick_frames_);
    turn_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(sample_rate * 0.005)));
    inv_turn_ = 1.0 / static_cast<double>(turn_frames_);
    steals_ = 0;
    fade_cuts_ = 0;
    reset();
}

void VoicePool::reset() noexcept
{
    for (std::size_t i = 0; i < slots_; ++i) {
        slots_array_[i] = Voice{};
    }
    // The stack pops from the back: shifter 0 is used first.
    free_count_ = live_shifters_;
    for (std::size_t i = 0; i < live_shifters_; ++i) {
        free_shifters_[i] = &shifter_states_[live_shifters_ - 1 - i];
    }
    active_ = 0;
    finished_count_ = 0;
    next_serial_ = 0;
    direction_ = PlayDirection::forward;
}

void VoicePool::free_slot(Voice& v) noexcept
{
    v.envelope.reset();
    v.sample = nullptr;
    v.owner = nullptr;
    v.source = KeySource::none;
    if (v.shifter != nullptr) {
        free_shifters_[free_count_++] = v.shifter;
        v.shifter = nullptr;
    }
}

KeySource VoicePool::note_on(const SamplerZone& zone, const void* owner, const PitchSet* pitches, std::uint8_t note,
                             float velocity, std::int64_t now) noexcept
{
    if (note > 127) {
        return KeySource::none;
    }
    if (!(velocity > 0.0f)) {
        note_off(note);
        return KeySource::none;
    }
    const Sample* zone_sample = zone.sample.get();
    if (zone_sample == nullptr) {
        return KeySource::none;
    }

    // Where the sound comes from (see the top of voice_pool.hpp), decided
    // before a voice is stolen for it.
    const double semitones =
        static_cast<double>(note) - static_cast<double>(zone.root_key) + zone.fine_tune_cents / 100.0;
    KeySource source = KeySource::not_cached;
    const Sample* sample = zone_sample;
    const void* voice_owner = owner;
    if (semitones == 0.0) {
        source = KeySource::root;
    } else if (pitches != nullptr && pitches->matches(zone) && pitches->current(note) != nullptr) {
        source = KeySource::cached;
        sample = pitches->current(note);
        voice_owner = pitches;
    } else if (zone.may_play_uncached && free_count_ > 0) {
        source = KeySource::live;
    } else if (pitches != nullptr && pitches->any(note) != nullptr) {
        source = KeySource::stale;
        sample = pitches->any(note);
        voice_owner = pitches;
    } else {
        return KeySource::not_cached;
    }

    std::size_t slot = voices_;
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slots_array_[i].envelope.idle()) {
            slot = i;
            break;
        }
    }
    if (slot == voices_) {
        slot = choose_victim();
        Voice& victim = slots_array_[slot];
        if (slots_ > voices_) {
            Voice& fading = slots_array_[free_fade_slot()];
            free_slot(fading); // a fade slot that was cut gives back its shifter
            fading = victim;   // takes the victim's shifter and its pending output with it
            victim.shifter = nullptr;
            fading.envelope.fade(declick_frames_);
            if (fading.envelope.idle()) {
                free_slot(fading);
            }
        }
        free_slot(victim);
        --active_;
        ++steals_;
    }

    Voice& v = slots_array_[slot];
    v.sample = sample;
    v.owner = voice_owner;
    v.shift = semitones;
    v.source = source;
    // Every source but live reads its sample (the zone's, or a copy at the
    // same rate) at the sample's own rate: issue #4's voice at 2^0.
    // Reverse (issue #16): the same rate, negative, from the last frame.
    direction_ = zone.direction; // one zone: its direction is the pool's
    const bool reverse = zone.direction == PlayDirection::reverse;
    const double rate = sample->sample_rate() / sample_rate_;
    v.rate = reverse ? -rate : rate;
    v.feed_rate = v.rate;
    v.inv_abs_rate = 1.0 / std::fabs(v.rate);
    v.position = reverse ? static_cast<double>(sample->frames() - 1) : 0.0;
    v.turn_left = 0;
    v.velocity = std::min(velocity, 1.0f);
    v.note = note;
    v.resampler = zone.resampler;
    v.linear.reset();
    if (source == KeySource::live) {
        v.shifter = free_shifters_[--free_count_];
        start_shifter(v);
    }
    v.serial = next_serial_++;
    v.start_time = now;
    v.frames_played = 0;
    v.envelope.start(zone.amp, sample_rate_);
    if (v.envelope.idle()) { // e.g. attack 0, decay 0, sustain 0: nothing to play
        free_slot(v);
        return source;
    }
    ++active_;
    return source;
}

void VoicePool::note_off(std::uint8_t note) noexcept
{
    for (std::size_t i = 0; i < voices_; ++i) {
        Voice& v = slots_array_[i];
        if (v.note == note && v.envelope.held()) {
            v.envelope.release();
            if (v.envelope.idle()) { // release time 0
                free_slot(v);
                --active_;
            }
        }
    }
}

void VoicePool::set_direction(PlayDirection direction) noexcept
{
    // Voices follow when they are next rendered (render_voice), each at its
    // own next turn point.
    direction_ = direction;
}

bool VoicePool::wants_turn(const Voice& v) const noexcept
{
    const double rate = v.source == KeySource::live ? v.feed_rate : v.rate;
    return v.turn_left == 0 && (rate < 0.0) != (direction_ == PlayDirection::reverse);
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
    rate = -rate;
    v.turn_left = turn_frames_;
    if (!live) {
        return;
    }
    // Turned at a chunk boundary (output frame `played`): this input is
    // heard shifter_lead_ frames later.
    ShifterState& s = *v.shifter;
    if (s.turn_count == ShifterState::max_turns) { // cannot happen (one turn per crossfade); be safe
        v.rate = -v.rate;
        s.turn_head = (s.turn_head + 1) % ShifterState::max_turns;
        --s.turn_count;
    }
    s.turn_at[(s.turn_head + s.turn_count) % ShifterState::max_turns] = played + shifter_lead_;
    ++s.turn_count;
}

std::size_t VoicePool::choose_victim() const noexcept
{
    // 1. The quietest released voice (ties: the oldest).
    std::size_t best = voices_;
    float best_level = 0.0f;
    for (std::size_t i = 0; i < voices_; ++i) {
        const Voice& v = slots_array_[i];
        if (v.envelope.stage() != AmpEnvelope::Stage::release) {
            continue;
        }
        const float level = v.envelope.level() * v.velocity;
        if (best == voices_ || level < best_level ||
            (level == best_level && v.serial < slots_array_[best].serial)) {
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
        const Voice& v = slots_array_[i];
        if (v.envelope.idle()) {
            return i;
        }
        const float level = v.envelope.level() * v.velocity;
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
    for (std::size_t i = 0; i < slots_; ++i) {
        if (slots_array_[i].owner == owner && !slots_array_[i].envelope.idle()) {
            return true;
        }
    }
    return false;
}

VoiceInfo VoicePool::info(std::size_t slot) const noexcept
{
    if (slot >= slots_) {
        return {};
    }
    const Voice& v = slots_array_[slot];
    VoiceInfo info;
    info.stage = v.envelope.stage();
    info.note = v.note;
    info.velocity = v.velocity;
    info.envelope_level = v.envelope.level();
    info.start_time = v.start_time;
    info.frames_played = v.frames_played;
    info.position = v.position;
    info.rate = v.rate;
    info.turning = v.turn_left > 0;
    info.source = v.source;
    info.shift_semitones = v.shift;
    info.sample = v.sample;
    info.owner = v.owner;
    return info;
}

namespace {

[[nodiscard]] inline bool inside(double position, double end) noexcept
{
    return position > -1.0 && position < end;
}

} // namespace

template <Resampler R, bool Stereo>
std::uint32_t VoicePool::render_voice(Voice& v, R& resampler, float* left, float* right,
                                      std::uint32_t frames) noexcept
{
    // Direction turns (issue #16): a voice turns when the zone's direction
    // differs from its own and no crossfade is in progress; a change during
    // a crossfade waits for it to end (so the gains never kink).
    std::uint32_t done = 0;
    while (done < frames && (v.turn_left > 0 || wants_turn(v))) {
        if (v.turn_left == 0) {
            turn(v, v.frames_played);
        }
        const std::uint32_t n = std::min(frames - done, v.turn_left);
        const std::uint32_t ended = render_plain<R, Stereo, true>(v, resampler, left + done, right + done, n);
        if (ended != still_sounding) {
            return ended + done;
        }
        done += n;
        if (v.turn_left == 0 && !inside(v.position, static_cast<double>(v.sample->frames()))) {
            return done; // the new direction ran out during the crossfade
        }
    }
    if (done == frames) {
        return still_sounding;
    }
    const std::uint32_t ended = render_plain<R, Stereo, false>(v, resampler, left + done, right + done, frames - done);
    return ended == still_sounding ? still_sounding : ended + done;
}

template <Resampler R, bool Stereo, bool Turning>
std::uint32_t VoicePool::render_plain(Voice& v, R& resampler, float* left, float* right,
                                      std::uint32_t frames) noexcept
{
    const Sample& sample = *v.sample;
    const float* c0 = sample.channel(0);
    const float* c1 = sample.channel(1);
    // Playable positions are (-1, frames): the last frame interpolates
    // towards the trailing guard zero (the first one, in reverse, towards
    // the leading one).
    const double end = static_cast<double>(sample.frames());
    const double declick = static_cast<double>(declick_frames_);
    const double rate = v.rate;
    double position = v.position;

    std::uint32_t ended = still_sounding;
    std::uint32_t i = 0;
    for (; i < frames; ++i) {
        const float env = v.envelope.next();
        if (v.envelope.idle()) { // the release or fade landed on 0: this frame is silent
            ended = i;
            break;
        }
        // Short fade as the sample runs out, so a sample that does not end
        // at zero doesn't click. `remaining`: output frames left.
        const double distance = rate >= 0.0 ? end - position : position + 1.0;
        const double remaining = distance * v.inv_abs_rate;
        float gain = env * v.velocity;
        if constexpr (Turning) {
            // The new direction fades in, the old one out, each with its own
            // fade at the end of the sample; a read past either end is 0.
            const float x = turn_gain(v.turn_left);
            float main_gain = 1.0f - x;
            if (remaining < declick) {
                main_gain *= static_cast<float>(remaining * inv_declick_);
            }
            const double tp = v.turn_position;
            const double turn_distance = v.turn_rate >= 0.0 ? end - tp : tp + 1.0;
            const double turn_remaining = turn_distance * v.inv_abs_rate;
            float old_gain = x;
            if (turn_remaining < declick) {
                old_gain *= static_cast<float>(turn_remaining * inv_declick_);
            }
            const bool main_in = inside(position, end);
            const bool turn_in = inside(tp, end);
            float l = 0.0f;
            float r = 0.0f;
            if (main_in) {
                l += resampler.read(c0, position, rate) * main_gain;
                if constexpr (Stereo) {
                    r += resampler.read(c1, position, rate) * main_gain;
                }
            }
            if (turn_in) {
                l += resampler.read(c0, tp, v.turn_rate) * old_gain;
                if constexpr (Stereo) {
                    r += resampler.read(c1, tp, v.turn_rate) * old_gain;
                }
            }
            if constexpr (Stereo) {
                left[i] += l * gain;
                right[i] += r * gain;
            } else {
                const float s = l * gain;
                left[i] += s;
                right[i] += s;
            }
            v.turn_position = tp + v.turn_rate;
            --v.turn_left;
            if (main_in) {
                position += rate; // a main read that ran out waits for the crossfade to end
            }
        } else {
            if (remaining < declick) {
                gain *= static_cast<float>(remaining * inv_declick_);
            }
            const float l = resampler.read(c0, position, rate);
            if constexpr (Stereo) {
                left[i] += l * gain;
                right[i] += resampler.read(c1, position, rate) * gain;
            } else {
                const float s = l * gain;
                left[i] += s;
                right[i] += s;
            }
            position += rate;
            if (position >= end || position <= -1.0) {
                ended = i + 1;
                ++i;
                break;
            }
        }
    }
    v.position = position;
    v.frames_played += i;
    return ended;
}

template <Resampler R, bool Stereo>
void VoicePool::feed(Voice& v, R& resampler, std::uint32_t frames) noexcept
{
    const Sample& sample = *v.sample;
    const float* c0 = sample.channel(0);
    const float* c1 = sample.channel(1);
    const double end = static_cast<double>(sample.frames());
    const double rate = v.feed_rate;
    double position = v.feed_position;
    float* f0 = feed_[0].data();
    float* f1 = feed_[1].data();
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (inside(position, end)) {
            f0[i] = resampler.read(c0, position, rate);
            if constexpr (Stereo) {
                f1[i] = resampler.read(c1, position, rate);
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
            f0[i] = f0[i] * (1.0f - x) + (turn_in ? resampler.read(c0, tp, v.turn_rate) * x : 0.0f);
            if constexpr (Stereo) {
                f1[i] = f1[i] * (1.0f - x) + (turn_in ? resampler.read(c1, tp, v.turn_rate) * x : 0.0f);
            }
            v.turn_position = tp + v.turn_rate;
            --v.turn_left;
        }
        position += rate;
    }
    v.feed_position = position;
}

void VoicePool::start_shifter(Voice& v) noexcept
{
    const bool stereo = v.sample->channel_count() == 2;
    PitchShifter& shifter = stereo ? v.shifter->stereo : v.shifter->mono;
    const bool reverse = v.feed_rate < 0.0;
    const double last = static_cast<double>(v.sample->frames() - 1);
    v.feed_position = reverse ? last : 0.0;
    v.shifter->turn_head = 0;
    v.shifter->turn_count = 0;
    switch (v.resampler) {
    case ResamplerKind::linear:
        if (stereo) {
            feed<LinearResampler, true>(v, v.linear, shifter.start_frames());
        } else {
            feed<LinearResampler, false>(v, v.linear, shifter.start_frames());
        }
        break;
    case ResamplerKind::sinc:
        if (stereo) {
            feed<SincResampler, true>(v, sinc_, shifter.start_frames());
        } else {
            feed<SincResampler, false>(v, sinc_, shifter.start_frames());
        }
        break;
    }
    const float* in[2] = {feed_[0].data(), feed_[1].data()};
    shifter.start(v.shift, in);
    v.shifter->read = shifter_chunk;
    // The shifted sound begins output_latency() frames after the note on and
    // lasts as long as the sample does: count the duration from there.
    const double latency = static_cast<double>(shifter.output_latency());
    v.position = reverse ? last - latency * v.rate : -latency * v.rate;
}

template <Resampler R, bool Stereo>
std::uint32_t VoicePool::render_shifted(Voice& v, R& resampler, float* left, float* right,
                                        std::uint32_t frames) noexcept
{
    ShifterState& state = *v.shifter;
    PitchShifter& shifter = Stereo ? state.stereo : state.mono;
    const double end = static_cast<double>(v.sample->frames());
    const double declick = static_cast<double>(declick_frames_);
    double rate = v.rate;
    double position = v.position;
    const float* in[2] = {feed_[0].data(), feed_[1].data()};
    float* out[2] = {state.out[0], state.out[1]};
    // Before its sound begins a live voice's position is outside the sample.
    const auto sounding_from = static_cast<std::int64_t>(shifter_latency_);

    std::uint32_t ended = still_sounding;
    std::uint32_t i = 0;
    for (; i < frames; ++i) {
        const float env = v.envelope.next();
        if (v.envelope.idle()) {
            ended = i;
            break;
        }
        const std::int64_t played = v.frames_played + static_cast<std::int64_t>(i);
        if (state.read == shifter_chunk) {
            if (wants_turn(v)) { // issue #16: the input turns at a chunk boundary
                turn(v, played);
                rate = v.rate;
            }
            feed<R, Stereo>(v, resampler, shifter_chunk);
            shifter.process(in, out, shifter_chunk);
            state.read = 0;
        }
        if (state.turn_count > 0 && played == state.turn_at[state.turn_head]) {
            rate = -rate; // a turn fed earlier is heard from this frame on
            state.turn_head = (state.turn_head + 1) % ShifterState::max_turns;
            --state.turn_count;
        }
        const double distance = rate >= 0.0 ? end - position : position + 1.0;
        const double remaining = distance * v.inv_abs_rate;
        float gain = env * v.velocity;
        if (remaining < declick) {
            gain *= static_cast<float>(remaining * inv_declick_);
        }
        const float l = state.out[0][state.read];
        if constexpr (Stereo) {
            left[i] += l * gain;
            right[i] += state.out[1][state.read] * gain;
        } else {
            const float s = l * gain;
            left[i] += s;
            right[i] += s;
        }
        ++state.read;
        position += rate;
        if (played >= sounding_from && (position >= end || position <= -1.0)) {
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

std::uint32_t VoicePool::render_voice(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    switch (v.resampler) {
    case ResamplerKind::linear:
        if (v.source == KeySource::live) {
            return v.sample->channel_count() == 2
                       ? render_shifted<LinearResampler, true>(v, v.linear, left, right, frames)
                       : render_shifted<LinearResampler, false>(v, v.linear, left, right, frames);
        }
        return v.sample->channel_count() == 2 ? render_voice<LinearResampler, true>(v, v.linear, left, right, frames)
                                              : render_voice<LinearResampler, false>(v, v.linear, left, right, frames);
    case ResamplerKind::sinc:
        if (v.source == KeySource::live) {
            return v.sample->channel_count() == 2
                       ? render_shifted<SincResampler, true>(v, sinc_, left, right, frames)
                       : render_shifted<SincResampler, false>(v, sinc_, left, right, frames);
        }
        return v.sample->channel_count() == 2 ? render_voice<SincResampler, true>(v, sinc_, left, right, frames)
                                              : render_voice<SincResampler, false>(v, sinc_, left, right, frames);
    }
    return 0;
}

void VoicePool::render(float* left, float* right, std::uint32_t frames, std::int64_t start) noexcept
{
    finished_count_ = 0;
    for (std::size_t s = 0; s < slots_; ++s) {
        Voice& v = slots_array_[s];
        if (v.envelope.idle()) {
            continue;
        }
        const std::uint32_t ended = render_voice(v, left, right, frames);
        if (ended == still_sounding) {
            continue;
        }
        free_slot(v);
        if (s < voices_) {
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
    }
}

} // namespace pun::engine
