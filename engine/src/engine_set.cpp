// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issues #135-#139, ADR 0166): capture and restore a set's state, and
// the change counter behind the unsaved dot. Control thread only; the audio
// thread does no work for any of it.

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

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
    clamp_osc(s.osc);
    if (s.osc.on()) { // an oscillator holds nothing of a sample (issue #168)
        const OscSettings osc = s.osc;
        s = defaults;
        s.osc = osc;
        return;
    }
    // Issue #350: SPEECH holds only its settings and renders, as the engine does.
    if (const auto speech = SpeechSound::make(s.speech, std::move(s.speech_renders)); speech != nullptr) {
        const SetSound given = std::move(s);
        s = defaults;
        s.speech = speech->settings();
        s.speech_renders.assign(speech->renders().begin(), speech->renders().end());
        s.speech_controls = given.speech_controls; // issue #351
        clamp_speech_controls(s.speech_controls);
        s.osc.oct = given.osc.oct;
        s.osc.cents = given.osc.cents;
        return;
    }
    s.speech_controls = defaults.speech_controls;
    s.speech = defaults.speech;
    s.speech_renders.clear();
    // Issue #196: a keymap holds only its zones, each clamped; zones without
    // a sample are dropped, past Keymap::max_zones the rest. SPEED 1, no
    // SLICES or warp: none of the sample fields apply.
    std::erase_if(s.keymap, [](const KeymapZone& z) { return z.sample == nullptr; });
    if (!s.keymap.empty()) {
        std::vector<KeymapZone> zones = std::move(s.keymap);
        if (zones.size() > Keymap::max_zones) {
            zones.resize(Keymap::max_zones);
        }
        for (KeymapZone& z : zones) {
            clamp_keymap_zone(z);
        }
        s = defaults;
        s.keymap = std::move(zones);
        return;
    }
    if (s.audio == nullptr) {
        s.shaped = false;
    }
    // Slicing (issue #183): a known PLAY mode; the markers sorted, without
    // repeats or negatives (at most 64 fit).
    SoundSlices& sl = s.slices;
    if (sl.play != PlayMode::keys && sl.play != PlayMode::slices) {
        sl.play = PlayMode::keys;
    }
    {
        std::array<std::int64_t, SoundSlices::capacity> m{};
        const std::span<const std::int64_t> given = sl.markers();
        std::size_t n = 0;
        for (const std::int64_t f : given) {
            m[n++] = std::max<std::int64_t>(f, 0);
        }
        std::sort(m.begin(), m.begin() + static_cast<std::ptrdiff_t>(n));
        const auto last = std::unique(m.begin(), m.begin() + static_cast<std::ptrdiff_t>(n));
        sl.set_markers(std::span<const std::int64_t>(m.data(), static_cast<std::size_t>(last - m.begin())));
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
    // Warp (issue #190): markers that can never be used (a negative frame,
    // a beat that isn't a positive number) are dropped; read_shape() checks
    // the rest against the trim and the bars.
    {
        std::array<WarpMarker, WarpMarkers::capacity> w{};
        std::size_t n = 0;
        for (const WarpMarker& m : sh.warp.markers()) {
            if (m.source > 0 && std::isfinite(m.beat) && m.beat > 0.0) {
                w[n++] = m;
            }
        }
        sh.warp.set_markers(std::span<const WarpMarker>(w.data(), n));
    }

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

// A dB level: NaN becomes `fallback`, above `max` is `max`; -inf stays.
float clamp_db(float db, float max, float fallback) noexcept
{
    return std::isnan(db) ? fallback : std::min(db, max);
}

template <typename P, std::size_t N, typename Info>
void clamp_params(std::array<float, N>& params, Info info, bool (*is_switch)(P) = nullptr) noexcept
{
    for (std::size_t i = 0; i < N; ++i) {
        const auto& in = info(static_cast<P>(i));
        float v = finite_clamp(params[i], in.min, in.max, in.def);
        if (is_switch != nullptr && is_switch(static_cast<P>(i))) {
            v = std::round(v); // as the setters
        }
        params[i] = v;
    }
}

void clamp_comp(SetCompressor& c) noexcept { clamp_params<CompParam>(c.params, comp_param_info); }

void clamp_fx_slot(SetFxSlot& s) noexcept
{
    if (!valid_effect_type(s.type)) {
        s = SetFxSlot{}; // empty, or a type this build doesn't know
        return;
    }
    if (!effect_has_rate_source(s.type) || s.rate_source >= rate_source_count) { // issue #302
        s.rate_source = 0;
    }
    s.mix = finite_clamp(s.mix, 0.0f, 1.0f, default_effect_mix(s.type));
    const EffectParams d = default_effect_params(s.type);
    for (std::size_t i = 0; i < effect_param_count; ++i) {
        if (!std::isfinite(s.params[i])) {
            s.params[i] = d.values[i];
        }
    }
}

void clamp_midi_fx_slot(SetMidiFxSlot& s) noexcept
{
    if (!valid_midi_fx_type(s.type)) {
        s = SetMidiFxSlot{};
        return;
    }
    const MidiFxParams d = default_midi_fx_params(s.type);
    for (std::size_t i = 0; i < midi_fx_param_count; ++i) {
        if (!std::isfinite(s.params[i])) {
            s.params[i] = d.values[i];
        }
    }
}

template <typename P, std::size_t N, typename Info>
std::array<float, N> defaults_of(Info info) noexcept
{
    std::array<float, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = info(static_cast<P>(i)).def;
    }
    return out;
}

// ---- clips and scenes (issue #138) ------------------------------------------

bool valid_id(std::uint32_t id) noexcept { return id != 0 && id <= set_id_max; }

// The store's name for an unnamed clip or scene (clip_store.cpp, scene.cpp).
void default_name(std::string& name, const char* prefix, std::uint32_t id)
{
    if (name.empty()) {
        char text[24];
        std::snprintf(text, sizeof text, "%s_%03u", prefix, static_cast<unsigned>(id));
        name = text;
    }
}

void clamp_clips_and_scenes(SetState& state)
{
    std::vector<SetClip>& clips = state.clips;
    clips.erase(std::remove_if(clips.begin(), clips.end(), [](const SetClip& c) { return !valid_id(c.id); }),
                clips.end());
    std::stable_sort(clips.begin(), clips.end(), [](const SetClip& a, const SetClip& b) { return a.id < b.id; });
    clips.erase(std::unique(clips.begin(), clips.end(), [](const SetClip& a, const SetClip& b) { return a.id == b.id; }),
                clips.end()); // the first of each id
    if (clips.size() > set_clips_max) {
        clips.resize(set_clips_max);
    }
    for (SetClip& c : clips) {
        c.contents = normalize(std::move(c.contents));
        default_name(c.contents.name, "CLIP", c.id);
    }
    const auto has_clip = [&](ClipId id) {
        const auto it = std::lower_bound(clips.begin(), clips.end(), id,
                                         [](const SetClip& c, ClipId v) { return c.id < v; });
        return it != clips.end() && it->id == id;
    };

    std::vector<SetScene>& scenes = state.scenes;
    std::set<SceneId> seen;
    scenes.erase(std::remove_if(scenes.begin(), scenes.end(),
                                [&](const SetScene& s) { return !valid_id(s.id) || !seen.insert(s.id).second; }),
                 scenes.end());
    if (scenes.size() > set_scenes_max) {
        for (std::size_t i = set_scenes_max; i < scenes.size(); ++i) {
            seen.erase(scenes[i].id);
        }
        scenes.resize(set_scenes_max);
    }
    for (SetScene& s : scenes) {
        SceneContents& c = s.contents;
        c = normalize(std::move(c));
        if (c.slots.size() > set_tracks_max) {
            c.slots.resize(set_tracks_max);
        }
        for (ClipId& slot : c.slots) {
            if (slot != no_clip && !has_clip(slot)) {
                slot = no_clip;
            }
        }
        default_name(c.name, "SCENE", s.id);
    }
}

// ---- the SONG CHAIN (issue #144) ----------------------------------------------

// After the scenes' clamp: a step must name one of the set's scenes.
void clamp_chain(SetState& state)
{
    std::set<SceneId> scenes;
    for (const SetScene& s : state.scenes) {
        scenes.insert(s.id);
    }
    std::vector<SetChainStep>& steps = state.chain.steps;
    std::erase_if(steps, [&scenes](const SetChainStep& s) { return scenes.count(s.scene) == 0; });
    if (steps.size() > chain_steps_max) {
        steps.resize(chain_steps_max);
    }
    for (SetChainStep& s : steps) {
        s.repeat = std::clamp(s.repeat, ChainStep::repeat_min, ChainStep::repeat_max);
        s.length = std::min(s.length, ChainStep::max_length);
    }
}

// ---- the modulators (issue #139) ----------------------------------------------

bool valid_mod_type(ModType type) noexcept
{
    return static_cast<std::uint8_t>(type) <= static_cast<std::uint8_t>(ModType::scene);
}

void clamp_set_modulator(ModulatorSettings& s) noexcept
{
    if (!valid_mod_type(s.type) || s.type == ModType::none) {
        s = ModulatorSettings{};
        return;
    }
    const ModulatorSettings d = default_modulator_settings(s.type);
    const std::size_t used = set_modulator_setting_count(s.type);
    for (std::size_t i = 0; i < mod_setting_count; ++i) {
        if (i >= used && i < mod_type_setting_count) { // the GATE's, after them, are every type's
            s.values[i] = 0.0f;
        } else if (!clamp_modulator_setting(s.type, i, s.values[i])) {
            s.values[i] = d.values[i]; // NaN
        }
    }
}

// A target the registry knows (any track up to set_tracks_max; the engine
// checks its own track count on restore).
bool valid_mod_target(const ModAddress& a) noexcept
{
    return static_cast<std::size_t>(a.domain) < mod_domain_count && mod_param_spec(a) != nullptr;
}

} // namespace

std::size_t set_modulator_setting_count(ModType type) noexcept
{
    switch (type) {
    case ModType::macro: return 7; // value, smoothing; A, INV, op, B, INV (issue #441)
    case ModType::lfo: return 8;
    case ModType::env: return 9;
    case ModType::note: return 6;
    case ModType::random: return 5;
    case ModType::step: return mod_type_setting_count; // 4 + 16 step values + FEEL (issue #285)
    case ModType::scene: return 2;                     // DEFAULT, SMOOTH (issue #258)
    case ModType::none: break;
    }
    return 0;
}

static_assert(static_cast<std::size_t>(MacroSetting::b_inv) == 6 &&
              static_cast<std::size_t>(LfoSetting::note_track) == 7 &&
              static_cast<std::size_t>(EnvSetting::note_track) == 8 &&
              static_cast<std::size_t>(NoteSetting::note_track) == 5 &&
              static_cast<std::size_t>(RandomSetting::note_track) == 4 &&
              static_cast<std::size_t>(StepSetting::feel) == mod_type_setting_count - 1 &&
              static_cast<std::size_t>(SceneModSetting::smooth_ms) == 1);

void clamp_set_modulators(SetModulators& mods) noexcept
{
    for (std::size_t m = 0; m < modulator_count; ++m) {
        ModulatorSettings& s = mods.slots[m];
        clamp_set_modulator(s);
        if (s.type == ModType::macro) { // issue #441: a MACRO doesn't read itself
            float& a = s.values[static_cast<std::size_t>(MacroSetting::a)];
            float& b = s.values[static_cast<std::size_t>(MacroSetting::b)];
            a = a == macro_a_of(m) ? 0.0f : a;
            b = b == macro_b_of(m) ? 0.0f : b;
        }
    }
    // SCENE's per-scene values (issue #258): by scene id, the first of each kept.
    for (std::size_t m = 0; m < modulator_count; ++m) {
        std::vector<ModSceneValue>& values = mods.scene_values[m];
        if (mods.slots[m].type != ModType::scene) {
            values.clear();
            continue;
        }
        std::erase_if(values, [](const ModSceneValue& v) { return !valid_id(v.scene) || std::isnan(v.value); });
        std::stable_sort(values.begin(), values.end(),
                         [](const ModSceneValue& a, const ModSceneValue& b) { return a.scene < b.scene; });
        values.erase(std::unique(values.begin(), values.end(),
                                 [](const ModSceneValue& a, const ModSceneValue& b) { return a.scene == b.scene; }),
                     values.end());
        if (values.size() > set_scenes_max) {
            values.resize(set_scenes_max); // shrinking: no allocation
        }
        for (ModSceneValue& v : values) {
            v.value = std::clamp(v.value, 0.0f, 1.0f);
        }
    }
    std::vector<ModAssignment>& list = mods.assignments;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < list.size() && kept < mod_assignment_capacity; ++i) {
        ModAssignment a = list[i];
        if (a.modulator >= modulator_count || std::isnan(a.from) || std::isnan(a.to)) {
            continue;
        }
        if (!mod_domain_layout(a.target.domain).per_track) {
            a.target.track = 0;
        }
        if (!valid_mod_target(a.target) ||
            (a.target.domain == ModDomain::modulator && a.target.slot == a.modulator)) {
            continue;
        }
        a.from = std::clamp(a.from, -1.0f, 1.0f);
        a.to = std::clamp(a.to, -1.0f, 1.0f);
        if (a.from == 0.0f && a.to == 0.0f) {
            continue; // ADR 0188: no range, no assignment
        }
        const bool twice = std::any_of(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(kept), [&](const ModAssignment& b) {
            return b.modulator == a.modulator && b.target == a.target && b.follow_selected == a.follow_selected;
        });
        if (!twice) {
            list[kept++] = a;
        }
    }
    list.resize(kept); // shrinking: no allocation
    mods.old_master_range = mods.old_master_range && std::any_of(list.begin(), list.end(), [](const ModAssignment& a) {
        return is_master_level(a.target);
    });
}


std::array<float, comp_param_count> default_comp_params() noexcept
{
    return defaults_of<CompParam, comp_param_count>(comp_param_info);
}

std::array<float, limit_param_count> default_limit_params() noexcept
{
    return defaults_of<LimitParam, limit_param_count>(limit_param_info);
}

void clamp_set_channel(SetChannel& c) noexcept
{
    c.level_db = clamp_db(c.level_db, track_level_max_db, 0.0f);
    c.pan = finite_clamp(c.pan, -1.0f, 1.0f, 0.0f);
    c.vari = finite_clamp(c.vari, static_cast<float>(VoicePool::min_vari), static_cast<float>(VoicePool::max_vari), 1.0f);
    clamp_comp(c.comp);
    for (SetFxSlot& s : c.fx.slots) {
        clamp_fx_slot(s);
    }
    for (SetMidiFxSlot& s : c.midi_fx.slots) {
        clamp_midi_fx_slot(s);
    }
}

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
    f.key_offset = finite_clamp(f.key_offset, -FilterSettings::max_key_offset, FilterSettings::max_key_offset,
                                df.key_offset); // issue #440
    f.resonance = finite_clamp(f.resonance, 0.0f, 1.0f, df.resonance);
    f.env_octaves =
        finite_clamp(f.env_octaves, -FilterSettings::max_env_octaves, FilterSettings::max_env_octaves, df.env_octaves);
    AmpEnvelopeSettings& fe = f.envelope; // ADR 0174
    const AmpEnvelopeSettings& dfe = df.envelope;
    fe.attack_seconds = finite_clamp(fe.attack_seconds, 0.0, AmpEnvelopeSettings::max_seconds, dfe.attack_seconds);
    fe.decay_seconds = finite_clamp(fe.decay_seconds, 0.0, AmpEnvelopeSettings::max_seconds, dfe.decay_seconds);
    fe.sustain_level = finite_clamp(fe.sustain_level, 0.0f, 1.0f, dfe.sustain_level);
    fe.release_seconds = finite_clamp(fe.release_seconds, 0.0, AmpEnvelopeSettings::max_seconds, dfe.release_seconds);
    f.env_velocity = finite_clamp(f.env_velocity, 0.0f, 1.0f, df.env_velocity);
    clamp_fm(t.fm); // issue #170
    clamp_pitch_env(t.pitch_env); // issue #333

    if (t.resampler != ResamplerKind::linear && t.resampler != ResamplerKind::sinc) {
        t.resampler = ResamplerKind::sinc;
    }
    for (PlayDirection* d : {&t.direction, &t.b_direction}) { // issue #442: each sound's
        if (*d != PlayDirection::forward && *d != PlayDirection::reverse && *d != PlayDirection::ping_pong) {
            *d = PlayDirection::forward;
        }
    }
    const TapeLength dt;
    for (TapeLength* tape : {&t.tape, &t.tape_b}) { // issue #443: A's and B's
        tape->length_seconds =
            finite_clamp(tape->length_seconds, 0.0, TapeLength::max_length_seconds, dt.length_seconds);
        tape->rewind_seconds =
            finite_clamp(tape->rewind_seconds, 0.0, TapeLength::max_rewind_seconds, dt.rewind_seconds);
        if (tape->mode != TapeMode::restart && tape->mode != TapeMode::resume) {
            tape->mode = dt.mode;
        }
    }
    t.b_offset_semitones = std::clamp(t.b_offset_semitones, -SamplerZone::max_b_offset, SamplerZone::max_b_offset);
    t.balance = finite_clamp(t.balance, 0.0f, 1.0f, 0.5f);
}

void clamp_set_transport(SetTransport& t) noexcept
{
    t.tempo_bpm = std::isnan(t.tempo_bpm) ? SetTransport{}.tempo_bpm
                                          : std::clamp(t.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm);
    t.beats_per_bar = std::clamp(t.beats_per_bar, set_beats_per_bar_min, set_beats_per_bar_max);
    const std::uint32_t unit = std::clamp(t.beat_unit, set_beat_unit_min, set_beat_unit_max);
    std::uint32_t pow2 = 1;
    while (pow2 * 2 <= unit) {
        pow2 *= 2;
    }
    t.beat_unit = pow2;
    if (t.launch_quantize != LaunchQuantize::beat && t.launch_quantize != LaunchQuantize::immediate) {
        t.launch_quantize = LaunchQuantize::bar;
    }
    t.add_last_bars = add_last_length_or_default(t.add_last_bars); // issue #372
}

void clamp_set_master(SetMaster& m) noexcept
{
    clamp_comp(m.comp);
    clamp_params<LimitParam>(m.limit, limit_param_info);
    m.level_db = clamp_db(m.level_db, master_level_max_db, 0.0f); // ADR 0372
}

void clamp_set_state(SetState& state)
{
    clamp_set_transport(state.transport);

    if (state.tracks.size() > set_tracks_max) {
        state.tracks.resize(set_tracks_max); // shrinking: no allocation
    }
    for (SetTrack& track : state.tracks) {
        clamp_set_track(track);
    }

    if (state.channels.size() > set_tracks_max) {
        state.channels.resize(set_tracks_max); // shrinking: no allocation
    }
    for (SetChannel& channel : state.channels) {
        clamp_set_channel(channel);
    }
    clamp_set_master(state.master);
    clamp_clips_and_scenes(state);
    clamp_chain(state);
    clamp_set_modulators(state.modulators);
    {
        // SCENE's values for scenes the set holds only (issue #258).
        std::set<SceneId> scenes;
        for (const SetScene& s : state.scenes) {
            scenes.insert(s.id);
        }
        for (std::vector<ModSceneValue>& values : state.modulators.scene_values) {
            std::erase_if(values, [&scenes](const ModSceneValue& v) { return scenes.count(v.scene) == 0; });
        }
    }

    // The TRACKS row (issue #140).
    std::vector<SetRowTrack>& row = state.row.tracks;
    std::vector<bool> seen(set_tracks_max, false);
    std::erase_if(row, [&seen](const SetRowTrack& e) {
        if (e.track >= set_tracks_max || seen[e.track]) {
            return true;
        }
        seen[e.track] = true;
        return false;
    });
    for (SetRowTrack& entry : row) {
        if (entry.name.size() > set_row_name_max) {
            std::size_t cut = set_row_name_max;
            while (cut > 0 && (static_cast<unsigned char>(entry.name[cut]) & 0xC0u) == 0x80u) {
                --cut; // not inside a UTF-8 character
            }
            entry.name.resize(cut);
        }
    }

    // MASTER's spectrum overlay (issue #226).
    std::vector<std::uint32_t>& overlay = state.spectrum.overlay;
    std::vector<bool> on(set_tracks_max, false);
    std::erase_if(overlay, [&on](std::uint32_t track) {
        if (track >= set_tracks_max || on[track]) {
            return true;
        }
        on[track] = true;
        return false;
    });
    if (overlay.size() > set_spectrum_overlay_max) {
        overlay.resize(set_spectrum_overlay_max);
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
    z.osc = t.a.osc; // issue #168
    z.b.osc = t.b.osc;
    z.slices = t.a.slices; // issue #183
    z.b.slices = t.b.slices;
    z.keymap = t.a.keymap.empty() ? nullptr : Keymap::make(t.a.keymap); // issue #196
    z.b.keymap = t.b.keymap.empty() ? nullptr : Keymap::make(t.b.keymap);
    z.speech = SpeechSound::make(t.a.speech, t.a.speech_renders); // issue #350
    z.b.speech = SpeechSound::make(t.b.speech, t.b.speech_renders);
    z.speech_controls = t.a.speech_controls; // issue #351
    z.b.speech_controls = t.b.speech_controls;
    z.amp = t.amp;
    z.filter = t.filter;
    z.fm = t.fm; // issue #170
    z.pitch_env = t.pitch_env; // issue #333
    z.resampler = t.resampler;
    z.may_play_uncached = t.may_play_uncached;
    z.direction = t.direction;
    z.b_direction = t.b_direction; // issue #442
    z.tape = t.tape;
    z.tape_b = t.tape_b; // issue #443
    z.b_offset_semitones = t.b_offset_semitones;
    z.balance = t.balance;
    return z;
}

SetTrack set_track_of(const SamplerZone& z)
{
    SetTrack t;
    set_sound_fields(t.a, z.sample, z.source, z.shape, z.loop, z.root_key, z.fine_tune_cents);
    set_sound_fields(t.b, z.b.sample, z.b.source, z.b.shape, z.b.loop, z.b.root_key, z.b.fine_tune_cents);
    t.a.osc = z.osc; // issue #168
    t.b.osc = z.b.osc;
    t.a.slices = z.slices; // issue #183
    t.b.slices = z.b.slices;
    for (const SoundSlot slot : {SoundSlot::a, SoundSlot::b}) { // issue #196
        if (const Keymap* km = keymap_of(z, slot); km != nullptr) {
            SetSound& s = slot == SoundSlot::a ? t.a : t.b;
            s = SetSound{};
            s.keymap.assign(km->zones().begin(), km->zones().end());
        }
        if (const SpeechSound* speech = speech_of(z, slot); speech != nullptr) { // issue #350
            SetSound& s = slot == SoundSlot::a ? t.a : t.b;
            const OscSettings osc = s.osc;
            s = SetSound{};
            s.speech = speech->settings();
            s.speech_renders.assign(speech->renders().begin(), speech->renders().end());
            s.speech_controls = slot == SoundSlot::a ? z.speech_controls : z.b.speech_controls; // issue #351
            s.osc.oct = osc.oct;
            s.osc.cents = osc.cents;
        }
    }
    t.amp = z.amp;
    t.filter = z.filter;
    t.fm = z.fm; // issue #170
    t.pitch_env = z.pitch_env; // issue #333
    t.resampler = z.resampler;
    t.may_play_uncached = z.may_play_uncached;
    t.direction = z.direction;
    t.b_direction = z.b_direction; // issue #442
    t.tape = z.tape;
    t.tape_b = z.tape_b; // issue #443
    t.b_offset_semitones = z.b_offset_semitones;
    t.balance = z.balance;
    return t;
}

void Engine::note_set_command(const Command& command) noexcept
{
    if (command.type == CommandType::set_tempo) {
        tempos_sent_.fetch_add(1, std::memory_order_acq_rel); // issue #339
        const double bpm = command.payload.set_tempo.bpm;
        // The clock refuses what it cannot follow (and NaN): no change then.
        if (bpm >= InternalClock::min_tempo_bpm && bpm <= InternalClock::max_tempo_bpm && bpm != set_tempo_bpm_) {
            set_tempo_bpm_ = bpm;
            bump_set_revision(set_change_transport);
        }
    } else if (command.type == CommandType::set_beats_per_bar) {
        // The meter (ADR 0323): 3 or 4; the clock refuses others.
        const std::uint32_t meter = command.payload.set_beats_per_bar.beats_per_bar;
        if (valid_beats_per_bar(meter) && meter != set_beats_per_bar_) {
            set_beats_per_bar_ = meter;
            bump_set_revision(set_change_transport);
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
        if (d.shape.mode == TimeMode::bars && d.shape.keep_pitch && followed_tempo_bpm_ != set_tempo_bpm_ &&
            d.shape.tempo_bpm == followed_tempo_bpm_) {
            d.shape.tempo_bpm = set_tempo_bpm_; // issue #339: it follows a scene's tempo; the set holds its own
        }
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
        bump_set_revision(set_change_tracks);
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

// ---- the mixer and FX (issue #137) ------------------------------------------

SetCompressor Engine::comp_set(const TrackCompressor& comp) noexcept
{
    SetCompressor c;
    c.on = comp.on();
    c.auto_makeup = comp.auto_makeup();
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        c.params[i] = comp.param(static_cast<CompParam>(i));
    }
    return c;
}


SetFxChain Engine::fx_set(std::size_t track) const
{
    SetFxChain c;
    if (track >= track_count_) {
        return c;
    }
    const FxChainStatus s = fx_[track]->status();
    c.bypass = s.bypass;
    for (std::size_t i = 0; i < fx_slot_count; ++i) {
        const FxSlotStatus& from = s.slots[i];
        if (from.type != EffectType::none) {
            c.slots[i] = {from.type, from.on, from.mix, from.params.values, from.rate_source};
        }
    }
    return c;
}

SetMidiFxChain Engine::midi_fx_set(std::size_t track) const
{
    SetMidiFxChain c;
    if (track >= track_count_) {
        return c;
    }
    const MidiFxChainStatus s = midi_fx_[track]->status();
    c.bypass = s.bypass;
    for (std::size_t i = 0; i < midi_fx_slot_count; ++i) {
        const MidiFxSlotStatus& from = s.slots[i];
        if (from.type != MidiFxType::none) {
            c.slots[i] = {from.type, from.on, from.params.values};
        }
    }
    return c;
}

SetChannel Engine::channel_set(std::size_t track) const
{
    SetChannel c;
    if (track >= track_count_) {
        return c;
    }
    const TrackChannel& ch = channels_[track];
    c.level_db = ch.level_db();
    c.pan = ch.pan();
    c.mute = ch.muted();
    c.solo = ch.soloed();
    c.vari = track_vari(track);
    c.comp = comp_set(comps_[track]);
    c.fx = fx_set(track);
    c.midi_fx = midi_fx_set(track);
    return c;
}

SetMaster Engine::master_set() const noexcept
{
    SetMaster m;
    m.comp = comp_set(master_comp_);
    m.limit_on = limiter_.on();
    m.limit_true_peak = limiter_.true_peak();
    for (std::size_t i = 0; i < limit_param_count; ++i) {
        m.limit[i] = limiter_.param(static_cast<LimitParam>(i));
    }
    m.level_db = master_fader_.level_db();
    return m;
}

// Each through its setter, and only what differs (the setters bump the
// revision). `want` is clamped.
void Engine::restore_channel(std::size_t t, const SetChannel& want)
{
    const SetChannel have = channel_set(t);
    if (have == want) {
        return;
    }
    if (have.level_db != want.level_db) {
        set_track_level(t, want.level_db);
    }
    if (have.pan != want.pan) {
        set_track_pan(t, want.pan);
    }
    if (have.mute != want.mute) {
        set_track_mute(t, want.mute);
    }
    if (have.solo != want.solo) {
        set_track_solo(t, want.solo);
    }
    if (have.vari != want.vari) { // issue #296
        set_track_vari(t, want.vari);
    }
    if (have.comp.on != want.comp.on) {
        set_track_comp_on(t, want.comp.on);
    }
    if (have.comp.auto_makeup != want.comp.auto_makeup) {
        set_track_comp_auto_makeup(t, want.comp.auto_makeup);
    }
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        if (have.comp.params[i] != want.comp.params[i]) {
            set_track_comp_param(t, static_cast<CompParam>(i), want.comp.params[i]);
        }
    }

    // TRACK FX: a slot of another type gets a new effect (at its defaults),
    // then its settings.
    for (std::size_t s = 0; s < fx_slot_count; ++s) {
        const SetFxSlot& w = want.fx.slots[s];
        SetFxSlot h = have.fx.slots[s];
        if (h.type != w.type) {
            set_track_fx(t, s, w.type);
            h = fx_set(t).slots[s];
        }
        if (w.type == EffectType::none) {
            continue;
        }
        if (h.on != w.on) {
            set_track_fx_on(t, s, w.on);
        }
        if (h.mix != w.mix) {
            set_track_fx_mix(t, s, w.mix);
        }
        if (h.rate_source != w.rate_source) { // issue #302
            set_track_fx_rate_source(t, s, w.rate_source);
        }
        for (std::size_t i = 0; i < effect_param_count; ++i) {
            if (h.params[i] != w.params[i]) {
                set_track_fx_param(t, s, i, w.params[i]);
            }
        }
    }
    if (have.fx.bypass != want.fx.bypass) {
        set_track_fx_bypass(t, want.fx.bypass);
    }

    for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
        const SetMidiFxSlot& w = want.midi_fx.slots[s];
        SetMidiFxSlot h = have.midi_fx.slots[s];
        if (h.type != w.type) {
            set_track_midi_fx(t, s, w.type);
            h = midi_fx_set(t).slots[s];
        }
        if (w.type == MidiFxType::none) {
            continue;
        }
        if (h.on != w.on) {
            set_track_midi_fx_on(t, s, w.on);
        }
        for (std::size_t i = 0; i < midi_fx_param_count; ++i) {
            if (h.params[i] != w.params[i]) {
                set_track_midi_fx_param(t, s, i, w.params[i]);
            }
        }
    }
    if (have.midi_fx.bypass != want.midi_fx.bypass) {
        set_track_midi_fx_bypass(t, want.midi_fx.bypass);
    }
}

bool Engine::restore_master(const SetMaster& given)
{
    SetMaster want = given;
    clamp_set_master(want);
    const SetMaster have = master_set();
    if (have == want) {
        return true;
    }
    if (have.comp.on != want.comp.on) {
        set_master_comp_on(want.comp.on);
    }
    if (have.comp.auto_makeup != want.comp.auto_makeup) {
        set_master_comp_auto_makeup(want.comp.auto_makeup);
    }
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        if (have.comp.params[i] != want.comp.params[i]) {
            set_master_comp_param(static_cast<CompParam>(i), want.comp.params[i]);
        }
    }
    if (have.limit_on != want.limit_on) {
        set_master_limit_on(want.limit_on);
    }
    if (have.limit_true_peak != want.limit_true_peak) {
        set_master_limit_true_peak(want.limit_true_peak);
    }
    for (std::size_t i = 0; i < limit_param_count; ++i) {
        if (have.limit[i] != want.limit[i]) {
            set_master_limit_param(static_cast<LimitParam>(i), want.limit[i]);
        }
    }
    if (have.level_db != want.level_db) {
        set_master_level_db(want.level_db);
    }
    return true;
}

// ---- the transport, for set-wide UNDO (issue #451) ----------------------------

SetTransport Engine::capture_transport() const noexcept
{
    SetTransport t;
    t.tempo_bpm = set_tempo_bpm_;
    t.beats_per_bar = set_beats_per_bar_; // the meter asked for (ADR 0323)
    t.beat_unit = 4;
    t.launch_quantize = launch_quantize();
    t.add_last_bars = add_last_bars();
    return t;
}

bool Engine::restore_transport(const SetTransport& given)
{
    SetTransport want = given;
    clamp_set_transport(want);
    const bool tempo = want.tempo_bpm >= InternalClock::min_tempo_bpm && want.tempo_bpm <= InternalClock::max_tempo_bpm &&
                       want.tempo_bpm != set_tempo_bpm_;
    const std::uint32_t meter = want.beats_per_bar == 3 ? 3u : 4u;
    const bool meter_changes = meter != set_beats_per_bar_;
    // All or nothing: room for every command first (one producer, this
    // thread: the room only grows until it pushes).
    const std::size_t needed = (tempo ? 1u : 0u) + (meter_changes ? 1u : 0u);
    if (needed > 0 && commands_.free_slots() < needed) {
        return false;
    }
    if (tempo) {
        (void)push_command(Command::make_set_tempo(want.tempo_bpm));
    }
    if (meter_changes) {
        (void)push_command(Command::make_set_beats_per_bar(meter));
    }
    set_launch_quantize(want.launch_quantize); // bumps only on a change
    set_add_last_bars(want.add_last_bars);
    return true;
}

std::uint32_t Engine::take_set_changes() noexcept
{
    std::uint32_t changes = set_changes_.exchange(0, std::memory_order_acq_rel);
    const auto seen = [&changes](std::uint64_t now, std::uint64_t& last, std::uint32_t part) {
        if (now != last) {
            last = now;
            changes |= part;
        }
    };
    seen(clip_store_.changes(), seen_clip_changes_, set_change_clips);
    seen(scene_store_.changes(), seen_scene_changes_, set_change_scenes);
    seen(chain_store_.changes(), seen_chain_changes_, set_change_chain);
    return changes;
}

// ---- clips and scenes (issue #138) ------------------------------------------

void Engine::capture_clips_and_scenes(SetState& state) const
{
    const std::vector<ClipId> ids = clip_store_.ids();
    state.clips.reserve(ids.size());
    for (const ClipId id : ids) {
        state.clips.push_back({id, clip_store_.get(id)->contents(), clip_store_.linked(id)});
    }
    state.scenes.reserve(scene_store_.size());
    for (const SceneId id : scene_store_.order()) {
        state.scenes.push_back({id, scene_store_.get(id)->contents()});
    }
}

bool Engine::restore_clips_and_scenes(const SetState& s)
{
    // Nothing plays on: a STOP ALL at once (the playing scene with it, so it
    // doesn't play into the new set) and every track's clip stopped
    // (a launch waiting for PLAY cancelled).
    bool ok = stop_all(LaunchQuantize::immediate);
    for (std::size_t t = 0; t < players_.size(); ++t) {
        ok = play_clip(t, no_clip) && ok;
    }
    // The undo history belongs to the set it was made in.
    clip_history_.clear();
    scene_history_.clear();
    deleted_scenes_.clear();

    std::vector<std::pair<ClipId, ClipContents>> clips;
    clips.reserve(s.clips.size());
    for (const SetClip& c : s.clips) {
        clips.emplace_back(c.id, c.contents);
    }
    (void)clip_store_.assign(clips);
    for (const SetClip& c : s.clips) {
        (void)clip_store_.set_linked(c.id, c.linked);
    }
    // After the clips, so every slot finds its clip (scene_contents_for_store
    // fits the slots to the track count and empties any that don't).
    std::vector<std::pair<SceneId, SceneContents>> scenes;
    scenes.reserve(s.scenes.size());
    for (const SetScene& sc : s.scenes) {
        scenes.emplace_back(sc.id, scene_contents_for_store(sc.contents));
    }
    (void)scene_store_.assign(scenes);
    return ok;
}

// ---- the modulators (issue #139) ----------------------------------------------

SetModulators Engine::modulators_set() const
{
    // The control thread's bank: what the calls left it as, never the audio
    // thread's copy.
    SetModulators s;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        s.slots[m] = mod_bank_.modulator(m);
        if (s.slots[m].type == ModType::none) {
            s.slots[m] = ModulatorSettings{}; // empty, as a set holds it
            continue;
        }
        const std::size_t used = set_modulator_setting_count(s.slots[m].type);
        for (std::size_t i = used; i < mod_type_setting_count; ++i) {
            s.slots[m].values[i] = 0.0f; // unused: as a set holds them
        }
        if (s.slots[m].type == ModType::scene) {
            s.scene_values[m] = mod_scene_values_[m]; // issue #258
        }
    }
    const std::span<const ModAssignment> list = mod_bank_.assignments();
    s.assignments.assign(list.begin(), list.end());
    s.old_master_range = mod_bank_.old_master_range(); // issue #359
    return s;
}

bool Engine::restore_modulators(const SetModulators& want)
{
    // Through the side queue, as the controls change them (push_mod): a
    // modulator whose settings differ gets them whole; the assignments keep
    // the longest run they share with the set from the start of the table,
    // then the rest are cut and the set's added in its order. One the
    // engine refuses (a track it doesn't have) is left out.
    const SetModulators have = modulators_set();
    std::size_t same = 0;
    while (same < have.assignments.size() && same < want.assignments.size() &&
           have.assignments[same] == want.assignments[same]) {
        ++same;
    }
    // Issue #451 (ADR 0477): all or nothing. Every push needs a slot in both
    // queues; with too few free, nothing is sent (false: try again). One
    // producer, this thread: the room only grows until it pushes. (A change
    // bigger than a queue can't wait for room: it goes as far as it gets.)
    {
        std::size_t needed = want.assignments.size() - same;
        for (std::size_t m = 0; m < modulator_count; ++m) {
            needed += have.slots[m] == want.slots[m] ? 0u : 1u;
        }
        needed += same < have.assignments.size() ? 1u : 0u;
        needed += mod_bank_.old_master_range() != want.old_master_range ? 1u : 0u;
        const bool fits = needed <= mod_requests_.capacity() && needed <= commands_.capacity();
        if (fits && (mod_requests_.free_slots() < needed || commands_.free_slots() < needed)) {
            return false;
        }
    }
    bool ok = true;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        if (!(have.slots[m] == want.slots[m])) {
            ok = set_modulator(m, want.slots[m]) != ModResult::queue_full && ok;
        }
    }
    if (same < have.assignments.size()) {
        ModRequest r;
        r.op = ModOp::truncate;
        r.count = static_cast<std::uint16_t>(same);
        ok = push_mod(r) != ModResult::queue_full && ok;
    }
    if (mod_bank_.old_master_range() != want.old_master_range) { // issue #359: before its assignments
        ModRequest r;
        r.op = ModOp::master_range;
        r.old_range = want.old_master_range;
        ok = push_mod(r) != ModResult::queue_full && ok;
    }
    for (std::size_t i = same; i < want.assignments.size(); ++i) {
        ok = assign_modulation(want.assignments[i]) != ModResult::queue_full && ok;
    }
    // SCENE's per-scene values (issue #258): the set's, for the scenes the
    // engine has, published once.
    bool changed = false;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        std::vector<ModSceneValue> values;
        if (mod_bank_.modulator(m).type == ModType::scene) {
            for (const ModSceneValue& v : want.scene_values[m]) {
                if (scene_store_.get(v.scene) != nullptr) {
                    values.push_back(v);
                }
            }
        }
        if (values != mod_scene_values_[m]) {
            mod_scene_values_[m] = std::move(values);
            changed = true;
        }
    }
    if (changed) {
        publish_mod_scene_values();
        bump_set_revision(set_change_modulators);
    }
    return ok;
}

// ---- a track as in a fresh set (issue #172) -----------------------------------

namespace {

// The setting a note-driven modulator's note_track is (none: the type has none).
std::optional<std::size_t> note_track_setting(ModType type) noexcept
{
    switch (type) {
    case ModType::lfo: return static_cast<std::size_t>(LfoSetting::note_track);
    case ModType::env: return static_cast<std::size_t>(EnvSetting::note_track);
    case ModType::note: return static_cast<std::size_t>(NoteSetting::note_track);
    case ModType::random: return static_cast<std::size_t>(RandomSetting::note_track);
    case ModType::step:
    case ModType::macro:
    case ModType::scene:
    case ModType::none: break;
    }
    return std::nullopt;
}

} // namespace

bool Engine::reset_track(std::size_t t)
{
    if (t >= track_count_) {
        return false;
    }
    bool ok = true;
    // What plays on it stops first.
    if (rec_status(t).phase != RecPhase::idle) {
        ok = press_rec(t) && ok;
    }
    ok = stop_clip(t) && ok;

    // The sound and the zone: clear_track_sound ends its voices and its take;
    // then the zone's settings as an empty set holds them (a root by hand
    // goes with the sound).
    ok = clear_track_sound(t) && ok;
    {
        const SetTrack empty_track{};
        std::lock_guard lock(shape_mutex_);
        Instrument& in = instrument(t);
        if (!(track_set_locked(in) == empty_track)) {
            restore_track_locked(in, empty_track);
        }
    }

    // The channel strip, CUE, the source, the monitor and the take length.
    restore_channel(t, SetChannel{});
    // COMP's and GATE's KEY (issues #256, #335; ADR 0300): the other tracks'
    // COMPs and GATEs keyed from it go back to SELF.
    for (std::size_t o = 0; o < track_count_; ++o) {
        if (o == t) {
            continue;
        }
        const FxChainStatus fx = track_fx(o);
        for (std::size_t s = 0; s < fx_slot_count; ++s) {
            if (effect_key_source(fx.slots[s].type, fx.slots[s].params.values[fx_key_param]) == static_cast<int>(t) + 1) {
                ok = set_track_fx_param(o, s, fx_key_param, static_cast<float>(fx_key_self)) && ok;
            }
        }
    }
    (void)set_track_cue(t, false);
    (void)set_track_source(t, TrackSource::none());
    (void)set_track_monitor(t, false);
    {
        std::lock_guard lock(tracks_mutex_);
        if (tracks_[t].take_bars != default_take_bars) {
            tracks_[t].take_bars = default_take_bars;
            publish_tracks_locked();
        }
    }

    // Its clip lane: the scenes' slots for it (published, no undo step).
    for (const SceneId id : std::vector<SceneId>(scene_store_.order())) {
        const std::shared_ptr<const Scene> scene = scene_store_.get(id);
        if (scene == nullptr || t >= scene->slot_count() || scene->contents().slots[t] == no_clip) {
            continue;
        }
        SceneContents contents = scene->contents();
        contents.slots[t] = no_clip;
        ok = scene_store_.update(id, std::move(contents)) && ok;
    }

    // Modulation: the assignments to it go; a modulator listening to its
    // notes listens to the selected track (SEL).
    const std::span<const ModAssignment> list = mod_bank_.assignments();
    const std::vector<ModAssignment> assignments(list.begin(), list.end());
    for (const ModAssignment& a : assignments) {
        if (!a.follow_selected && a.target.track == t && mod_domain_layout(a.target.domain).per_track) {
            ok = remove_modulation(a.modulator, a.target, a.follow_selected) != ModResult::queue_full && ok;
        }
    }
    for (std::size_t m = 0; m < modulator_count; ++m) {
        const ModulatorSettings& s = mod_bank_.modulator(m);
        const std::optional<std::size_t> setting = note_track_setting(s.type);
        if (setting && s.values[*setting] == static_cast<float>(t)) {
            ok = set_modulator_setting(m, *setting, static_cast<float>(mod_note_track_selected)) !=
                     ModResult::queue_full &&
                 ok;
        }
    }
    return ok;
}

SetState Engine::capture_set() const
{
    SetState state;
    // The tempo and meter as asked for, a beat a quarter note (ADR 0323),
    // the launch quantize, + ADD LAST's length (issue #372).
    state.transport = capture_transport();
    {
        std::lock_guard lock(shape_mutex_);
        state.tracks.reserve(track_count_);
        for (std::size_t i = 0; i < track_count_; ++i) {
            state.tracks.push_back(track_set_locked(instrument(i)));
        }
    }
    drop_unused_speech(state.tracks);
    while (!state.tracks.empty() && state.tracks.back().empty()) {
        state.tracks.pop_back();
    }
    state.channels.reserve(track_count_);
    for (std::size_t i = 0; i < track_count_; ++i) {
        state.channels.push_back(channel_set(i));
    }
    while (!state.channels.empty() && state.channels.back().empty()) {
        state.channels.pop_back();
    }
    state.master = master_set();
    capture_clips_and_scenes(state);
    capture_chain(state);
    state.modulators = modulators_set();
    return state;
}

// ---- one track's parts (issue #182, ADR 0208) ----------------------------------

SetTrack Engine::capture_track(std::size_t t) const
{
    if (t >= track_count_) {
        return SetTrack{};
    }
    std::vector<SetTrack> track(1);
    {
        std::lock_guard lock(shape_mutex_);
        track[0] = track_set_locked(instrument(t));
    }
    drop_unused_speech(track);
    return std::move(track[0]);
}

bool Engine::restore_track(std::size_t t, const SetTrack& track)
{
    if (t >= track_count_) {
        return false;
    }
    SetTrack want = track;
    clamp_set_track(want);
    std::lock_guard lock(shape_mutex_);
    Instrument& in = instrument(t);
    if (!holds_track_locked(in, want)) {
        restore_track_locked(in, want);
    }
    return true;
}

bool Engine::restore_track_channel(std::size_t t, const SetChannel& channel)
{
    if (t >= track_count_) {
        return false;
    }
    SetChannel want = channel;
    clamp_set_channel(want);
    restore_channel(t, want);
    return true;
}

bool Engine::restore_modulator_bank(const SetModulators& modulators)
{
    SetModulators want = modulators;
    clamp_set_modulators(want);
    return restore_modulators(want);
}

bool Engine::restore_set(const SetState& state)
{
    SetState s = state;
    clamp_set_state(s);
    bool ok = true;
    if (s.transport.tempo_bpm != set_tempo_bpm_ || s.transport.tempo_bpm != song_tempo_bpm()) { // issue #339: a scene's
        ok = push_command(Command::make_set_tempo(s.transport.tempo_bpm)) && ok;
    }
    // The meter (ADR 0323): 3/4 or 4/4 (any other loads as 4/4), from the
    // grid's next bar line.
    {
        const std::uint32_t meter = s.transport.beats_per_bar == 3 ? 3u : 4u;
        if (meter != set_beats_per_bar_) {
            ok = push_command(Command::make_set_beats_per_bar(meter)) && ok;
        }
    }
    set_launch_quantize(s.transport.launch_quantize); // bumps only on a change
    set_add_last_bars(s.transport.add_last_bars); // issue #372; likewise
    // Clips and scenes (issue #138) first: what plays stops before the
    // tracks' sounds change under it.
    ok = restore_clips_and_scenes(s) && ok;
    restore_chain(s); // after the scenes: its steps name them (issue #144)

    // Each track's instrument, through the publish path. A track the set
    // leaves out is emptied; one that already holds what the set holds is
    // left alone (nothing is published for it).
    {
        const SetTrack empty_track{};
        std::lock_guard lock(shape_mutex_);
        for (std::size_t i = 0; i < track_count_; ++i) {
            const SetTrack& want = i < s.tracks.size() ? s.tracks[i] : empty_track;
            Instrument& in = instrument(i);
            if (holds_track_locked(in, want)) {
                continue;
            }
            restore_track_locked(in, want);
        }
    }

    // The mixer and FX (issue #137), through their setters: the audio
    // thread picks them up at its next block, as from the controls. A
    // channel the set leaves out goes back to its defaults.
    const SetChannel default_channel{};
    for (std::size_t i = 0; i < track_count_; ++i) {
        restore_channel(i, i < s.channels.size() ? s.channels[i] : default_channel);
    }
    restore_master(s.master);
    // The modulators (issue #139) last, so their targets are in place.
    ok = restore_modulators(s.modulators) && ok;
    // KEEP PITCH (issue #188): a sound the set left as it was follows the
    // set's tempo too (a new one took it as it was published).
    (void)follow_tempo();
    plan_scene_tempos(); // issue #339
    return ok;
}

} // namespace pun::engine
