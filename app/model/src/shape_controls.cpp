#include <pun/ui/shape_controls.hpp>

#include <pun/engine/loop.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/ui/note_name.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pun::ui {

namespace {

using engine::SoundSlot;

constexpr std::array<ShapeCtlSpec, shape_ctl_count> specs{{
    {ShapeCtl::sound, CtlKind::choice, CtlSection::time, 56, "Sound", "sound"},
    {ShapeCtl::time_mode, CtlKind::choice, CtlSection::time, 80, "Time", "time_mode"},
    {ShapeCtl::time_value, CtlKind::tile, CtlSection::time, 88, "Speed", "time"},
    {ShapeCtl::time_readout, CtlKind::display, CtlSection::time, 168, "", "time_readout"},
    {ShapeCtl::root_down, CtlKind::tap, CtlSection::root, 44, "Root", "root_down"},
    {ShapeCtl::root_up, CtlKind::tap, CtlSection::root, 44, "", "root_up"},
    {ShapeCtl::root_fine, CtlKind::tile, CtlSection::root, 72, "Fine", "root_fine"},
    {ShapeCtl::set_root, CtlKind::tap, CtlSection::root, 112, "", "set_root"},
    {ShapeCtl::direction, CtlKind::choice, CtlSection::play, 80, "Direction", "direction"},
    {ShapeCtl::loop_on, CtlKind::on, CtlSection::play, 48, "Loop", "loop"},
    {ShapeCtl::crossfade, CtlKind::tile, CtlSection::play, 80, "X-Fade", "crossfade"},
    {ShapeCtl::envelope, CtlKind::choice, CtlSection::env, 78, "Envelope", "envelope"},
    {ShapeCtl::attack, CtlKind::tile, CtlSection::env, 72, "Attack", "attack"},
    {ShapeCtl::decay, CtlKind::tile, CtlSection::env, 72, "Decay", "decay"},
    {ShapeCtl::sustain, CtlKind::tile, CtlSection::env, 64, "Sustain", "sustain"},
    {ShapeCtl::release, CtlKind::tile, CtlSection::env, 72, "Release", "release"},
    // Issue #152: in the places of the four above (their widths).
    {ShapeCtl::filter_attack, CtlKind::tile, CtlSection::env, 72, "Attack", "filter_attack"},
    {ShapeCtl::filter_decay, CtlKind::tile, CtlSection::env, 72, "Decay", "filter_decay"},
    {ShapeCtl::filter_sustain, CtlKind::tile, CtlSection::env, 64, "Sustain", "filter_sustain"},
    {ShapeCtl::filter_release, CtlKind::tile, CtlSection::env, 72, "Release", "filter_release"},
    {ShapeCtl::filter_vel, CtlKind::tile, CtlSection::env, 56, "Vel", "filter_vel"},
    {ShapeCtl::tape_on, CtlKind::on, CtlSection::tape, 48, "Tape", "tape"},
    {ShapeCtl::tape_length, CtlKind::slider, CtlSection::tape, 140, "Length", "tape_length"},
    {ShapeCtl::tape_rewind, CtlKind::tile, CtlSection::tape, 72, "Rewind", "tape_rewind"},
    {ShapeCtl::tape_mode, CtlKind::choice, CtlSection::tape, 96, "Mode", "tape_mode"},
    {ShapeCtl::tape_left, CtlKind::display, CtlSection::tape, 120, "Tape Left", "tape_left"},
    {ShapeCtl::filter_type, CtlKind::choice, CtlSection::filter, 64, "Filter", "filter"},
    {ShapeCtl::cutoff, CtlKind::tile, CtlSection::filter, 80, "Cutoff", "cutoff"},
    {ShapeCtl::reso, CtlKind::tile, CtlSection::filter, 64, "Reso", "reso"},
    {ShapeCtl::filter_env, CtlKind::tile, CtlSection::filter, 72, "Env", "filter_env"},
    {ShapeCtl::rec_into_a, CtlKind::tap, CtlSection::new_a, 80, "Rec A", "rec_into_a"},
    {ShapeCtl::keep_into_a_1, CtlKind::tap, CtlSection::new_a, 44, "Keep A", "keep_into_a_1"},
    {ShapeCtl::keep_into_a_2, CtlKind::tap, CtlSection::new_a, 44, "", "keep_into_a_2"},
    {ShapeCtl::keep_into_a_4, CtlKind::tap, CtlSection::new_a, 44, "", "keep_into_a_4"},
    {ShapeCtl::load_into_a, CtlKind::tap, CtlSection::new_a, 80, "", "load_into_a"},
    {ShapeCtl::balance, CtlKind::slider, CtlSection::ab, 126, "A/B", "balance"}, // issue #152: 140 -> 126, 1280 keeps two pages
    {ShapeCtl::b_offset, CtlKind::tile, CtlSection::ab, 72, "B Offset", "b_offset"},
    {ShapeCtl::rec_into_b, CtlKind::tap, CtlSection::ab, 80, "Rec B", "rec_into_b"},
    {ShapeCtl::keep_into_b_1, CtlKind::tap, CtlSection::ab, 44, "Keep B", "keep_into_b_1"},
    {ShapeCtl::keep_into_b_2, CtlKind::tap, CtlSection::ab, 44, "", "keep_into_b_2"},
    {ShapeCtl::keep_into_b_4, CtlKind::tap, CtlSection::ab, 44, "", "keep_into_b_4"},
    {ShapeCtl::load_into_b, CtlKind::tap, CtlSection::ab, 116, "", "load_into_b"},
}};

constexpr std::size_t idx(ShapeCtl c) noexcept
{
    return static_cast<std::size_t>(c);
}

std::size_t slot_index(SoundSlot s) noexcept
{
    return s == SoundSlot::b ? 1 : 0;
}

bool has_b(const engine::SamplerZone& zone) noexcept
{
    return zone.b.sample != nullptr || zone.b.source != nullptr;
}

bool has_a(const engine::SamplerZone& zone) noexcept
{
    return zone.sample != nullptr || zone.source != nullptr;
}

// The sound the per-sound controls edit: B only when there is one.
SoundSlot target_of(const engine::SamplerZone& zone, const ShapeCtlContext& c) noexcept
{
    return c.target == SoundSlot::b && has_b(zone) ? SoundSlot::b : SoundSlot::a;
}

std::string fmt(const char* format, double v)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}

float time_value_of(const engine::SoundShape& shape) noexcept
{
    switch (shape.mode) {
    case engine::TimeMode::speed: return static_cast<float>(shape.speed);
    case engine::TimeMode::bars: return static_cast<float>(shape.bars);
    case engine::TimeMode::seconds: return static_cast<float>(shape.seconds);
    }
    return 1.0f;
}

// A knob at its minimum means 0 for these (no attack, an instant rewind):
// their exponential range cannot reach 0 itself.
bool zero_at_min(ShapeCtl c) noexcept
{
    return c == ShapeCtl::attack || c == ShapeCtl::decay || c == ShapeCtl::release || c == ShapeCtl::tape_rewind ||
           c == ShapeCtl::filter_attack || c == ShapeCtl::filter_decay || c == ShapeCtl::filter_release;
}

// A filter tile's amp twin (the same range and curve, 0174).
ShapeCtl amp_twin(ShapeCtl c) noexcept
{
    return shape_ctl_place_of(c).value_or(c);
}

double knob_seconds(ShapeCtl c, float value)
{
    const auto spec = shape_ctl_value_spec(c);
    if (zero_at_min(c) && value <= spec.min * 1.0001f) {
        return 0.0;
    }
    return static_cast<double>(std::clamp(value, spec.min, spec.max));
}

} // namespace

const ShapeCtlSpec& shape_ctl_spec(ShapeCtl ctl) noexcept
{
    return specs[std::min(idx(ctl), shape_ctl_count - 1)];
}

std::optional<ShapeCtl> shape_ctl_place_of(ShapeCtl ctl) noexcept
{
    switch (ctl) {
    case ShapeCtl::filter_attack: return ShapeCtl::attack;
    case ShapeCtl::filter_decay: return ShapeCtl::decay;
    case ShapeCtl::filter_sustain: return ShapeCtl::sustain;
    case ShapeCtl::filter_release: return ShapeCtl::release;
    default: return std::nullopt;
    }
}

bool shape_ctl_in_view(ShapeCtl ctl, EnvView env) noexcept
{
    switch (ctl) {
    case ShapeCtl::attack:
    case ShapeCtl::decay:
    case ShapeCtl::sustain:
    case ShapeCtl::release: return env == EnvView::amp;
    case ShapeCtl::filter_attack:
    case ShapeCtl::filter_decay:
    case ShapeCtl::filter_sustain:
    case ShapeCtl::filter_release:
    case ShapeCtl::filter_vel: return env == EnvView::filter;
    default: return true;
    }
}

std::vector<std::string> shape_ctl_choices(ShapeCtl ctl)
{
    switch (ctl) {
    case ShapeCtl::sound: return {"A", "B"};
    case ShapeCtl::time_mode: return {"SPEED", "BARS", "S"};
    case ShapeCtl::direction: return {"FWD", "REV", "P-P"};
    case ShapeCtl::tape_mode: return {"RESTART", "RESUME"};
    case ShapeCtl::filter_type: return {"OFF", "LP", "HP", "BP"};
    case ShapeCtl::envelope: return {"AMP", "FILTER"};
    default: return {};
    }
}

std::string_view time_label(engine::TimeMode mode) noexcept
{
    switch (mode) {
    case engine::TimeMode::speed: return "Speed";
    case engine::TimeMode::bars: return "Bars";
    case engine::TimeMode::seconds: return "Seconds";
    }
    return "Speed";
}

ValueSpec shape_ctl_value_spec(ShapeCtl ctl, engine::TimeMode mode)
{
    using engine::AmpEnvelopeSettings;
    using engine::FilterSettings;
    using engine::TapeLength;
    // Issue #152: the filter's A, D and R have the amp's ranges and curves
    // (0174); its Sustain starts at 0 (its default) on a double-click.
    if (ctl == ShapeCtl::filter_sustain) {
        return {0.0f, 1.0f, FilterSettings::default_envelope.sustain_level, 2, Curve::linear, ""};
    }
    if (shape_ctl_place_of(ctl)) {
        auto spec = shape_ctl_value_spec(amp_twin(ctl), mode);
        const auto& d = FilterSettings::default_envelope;
        spec.def = static_cast<float>(ctl == ShapeCtl::filter_attack  ? d.attack_seconds
                                      : ctl == ShapeCtl::filter_decay ? d.decay_seconds
                                                                      : d.release_seconds);
        return spec;
    }
    switch (ctl) {
    case ShapeCtl::filter_vel: return {0.0f, 100.0f, 0.0f, 0, Curve::linear, "%"};
    case ShapeCtl::time_value:
        switch (mode) {
        case engine::TimeMode::speed:
            return {static_cast<float>(engine::SoundShape::min_speed), static_cast<float>(engine::SoundShape::max_speed),
                    1.0f, 3, Curve::exponential, "X"};
        case engine::TimeMode::bars: return {0.5f, 64.0f, 1.0f, 2, Curve::exponential, ""};
        case engine::TimeMode::seconds: return {0.05f, 120.0f, 1.0f, 2, Curve::exponential, "S"};
        }
        break;
    case ShapeCtl::root_fine: return {-50.0f, 50.0f, 0.0f, 0, Curve::linear, " CT", true};
    case ShapeCtl::crossfade:
        return {1.0f, static_cast<float>(engine::ZoneLoop::max_crossfade_ms),
                static_cast<float>(engine::ZoneLoop::default_crossfade_ms), 0, Curve::exponential, "MS"};
    case ShapeCtl::attack:
        return {0.001f, static_cast<float>(AmpEnvelopeSettings::max_seconds), 0.002f, 3, Curve::exponential, "S"};
    case ShapeCtl::decay:
        return {0.001f, static_cast<float>(AmpEnvelopeSettings::max_seconds), 0.001f, 3, Curve::exponential, "S"};
    case ShapeCtl::release:
        return {0.001f, static_cast<float>(AmpEnvelopeSettings::max_seconds),
                static_cast<float>(AmpEnvelopeSettings{}.release_seconds), 3, Curve::exponential, "S"}; // ADR 0195
    case ShapeCtl::sustain: return {0.0f, 1.0f, 1.0f, 2, Curve::linear, ""};
    case ShapeCtl::tape_length:
        return {0.1f, static_cast<float>(TapeLength::max_length_seconds),
                static_cast<float>(TapeLength::default_length_seconds), 1, Curve::exponential, "S"};
    case ShapeCtl::tape_rewind:
        return {0.01f, static_cast<float>(TapeLength::max_rewind_seconds), 0.01f, 2, Curve::exponential, "S"};
    case ShapeCtl::cutoff:
        return {static_cast<float>(FilterSettings::min_cutoff_hz), static_cast<float>(FilterSettings::max_cutoff_hz),
                static_cast<float>(FilterSettings::max_cutoff_hz), 0, Curve::exponential, "HZ"};
    case ShapeCtl::reso: return {0.0f, 1.0f, 0.0f, 2, Curve::linear, ""};
    case ShapeCtl::filter_env:
        return {-static_cast<float>(FilterSettings::max_env_octaves), static_cast<float>(FilterSettings::max_env_octaves),
                0.0f, 1, Curve::linear, " OCT", true};
    case ShapeCtl::balance: return {0.0f, 1.0f, 0.5f, 2, Curve::linear, ""};
    case ShapeCtl::b_offset:
        return {-static_cast<float>(engine::SamplerZone::max_b_offset),
                static_cast<float>(engine::SamplerZone::max_b_offset), 0.0f, 0, Curve::linear, "ST", true};
    default: break;
    }
    return {};
}

// ---------------------------------------------------------------------------
// Text

std::array<std::string, 3> time_readouts(const ShapeSound& sound)
{
    if (!sound.present || !sound.shapeable) {
        return {};
    }
    const auto& r = sound.readout;
    return {fmt("SPEED %.3f X", r.speed), fmt("%.2f S  ", r.seconds) + fmt("%.2f BARS", r.bars),
            fmt("PITCH %+.2f ST", r.semitones)};
}

std::vector<TapeLeft> tape_left(const std::vector<Playhead>& heads, const engine::TapeLength& tape)
{
    std::vector<TapeLeft> out;
    if (!tape.on || tape.length_seconds <= 0.0) {
        return out;
    }
    for (const auto& h : heads) {
        if (h.tape_left_ms == engine::VoicePositionEvent::no_tape) {
            continue;
        }
        const double f = static_cast<double>(h.tape_left_ms) / (tape.length_seconds * 1000.0);
        out.push_back({note_name(h.note), static_cast<float>(std::clamp(f, 0.0, 1.0))});
    }
    return out;
}

std::string shape_root_text(const engine::SamplerZone& zone, const ShapeKeys& keys, SoundSlot sound)
{
    const bool b = has_b(zone);
    if (sound == SoundSlot::b && !b) {
        sound = SoundSlot::a;
    }
    const engine::SamplerSound s = engine::sound_of(zone, sound);
    if (s.sample == nullptr && s.source == nullptr) {
        return {};
    }
    const auto& k = keys[slot_index(sound)];
    std::string out = b ? (sound == SoundSlot::b ? "B " : "A ") : "";
    if (k.keyed && k.origin == engine::RootOrigin::unknown) {
        return out + "ROOT UNKNOWN: C3 = ORIGINAL PITCH"; // ADR 0150
    }
    // Keyed: the engine's root in effect; else (no source: the engine's own
    // test tone) the zone's, as given. The cents are the sound's pitch above
    // the root: minus the fine tune.
    const int note = k.keyed ? k.note : s.root_key;
    const double cents = k.keyed ? k.cents : -s.fine_tune_cents;
    char c[16];
    std::snprintf(c, sizeof c, "%+03d", static_cast<int>(std::lround(cents)));
    out += "ROOT " + note_name(note) + " " + c + " CT";
    switch (k.keyed ? k.origin : engine::RootOrigin::given) {
    case engine::RootOrigin::detected: out += " (DETECTED)"; break;
    case engine::RootOrigin::by_hand: out += " (BY HAND)"; break;
    case engine::RootOrigin::given: out += " (GIVEN)"; break;
    case engine::RootOrigin::unknown: break;
    }
    return out;
}

// ---------------------------------------------------------------------------
// States

ShapeCtlStates shape_ctl_states(const engine::SamplerZone& zone, const ShapeKeys& keys, const ShapeCtlContext& context,
                                const std::vector<Playhead>& heads)
{
    ShapeCtlStates st{};
    const bool b = has_b(zone);
    const SoundSlot target = target_of(zone, context);
    const engine::SamplerSound snd = engine::sound_of(zone, target);
    const ShapeSound sound = shape_sound(zone, target);
    const auto& key = keys[slot_index(target)];
    const auto set = [&](ShapeCtl c) -> ShapeCtlState& { return st[idx(c)]; };

    set(ShapeCtl::sound).index = static_cast<int>(slot_index(target));
    if (!b) {
        set(ShapeCtl::sound).reason = "NO B";
    }

    // TIME (0025, 0026).
    const char* no_source = !has_a(zone) ? "NO SOUND" : (sound.shapeable ? "" : "NO SOURCE");
    set(ShapeCtl::time_mode).index = static_cast<int>(snd.shape.mode);
    set(ShapeCtl::time_mode).reason = no_source;
    set(ShapeCtl::time_value).value = time_value_of(snd.shape);
    set(ShapeCtl::time_value).reason = no_source;
    {
        const auto lines = time_readouts(sound);
        auto& t = set(ShapeCtl::time_readout).text;
        t = sound.shapeable ? lines[0] + "\n" + lines[1] + "\n" + lines[2] : std::string(no_source);
    }

    // ROOT (0025, 0034, 0037): the engine's root by hand; a sound without
    // a source (given) has none to set.
    const char* given = key.keyed ? "" : "GIVEN";
    set(ShapeCtl::root_down).text = "-";
    set(ShapeCtl::root_up).text = "+";
    set(ShapeCtl::root_down).reason = given;
    set(ShapeCtl::root_up).reason = given;
    set(ShapeCtl::root_fine).value = static_cast<float>(key.keyed ? key.cents : -snd.fine_tune_cents);
    set(ShapeCtl::root_fine).reason = given;
    set(ShapeCtl::set_root).active = key.armed;
    set(ShapeCtl::set_root).text = key.armed ? "PLAY A KEY" : "SET ROOT";
    set(ShapeCtl::set_root).reason = given;

    // Direction and the loop (0042, 0046): P-P without the loop is struck.
    set(ShapeCtl::direction).index = static_cast<int>(zone.direction);
    if (const char* refusal = engine::direction_refusal(zone)) {
        set(ShapeCtl::direction).struck = refusal;
    }
    set(ShapeCtl::loop_on).on = snd.loop.on;
    set(ShapeCtl::crossfade).value = static_cast<float>(snd.loop.crossfade_ms);
    set(ShapeCtl::crossfade).dim = !snd.loop.on;

    // The amp envelope (0055).
    set(ShapeCtl::attack).value = static_cast<float>(zone.amp.attack_seconds);
    set(ShapeCtl::decay).value = static_cast<float>(zone.amp.decay_seconds);
    set(ShapeCtl::sustain).value = zone.amp.sustain_level;
    set(ShapeCtl::release).value = static_cast<float>(zone.amp.release_seconds);
    // Issue #152 (ADR 0174): the switch, the filter's ADSR and VEL; those dim
    // with the filter off, as its other controls.
    set(ShapeCtl::envelope).index = context.env == EnvView::filter ? 1 : 0;
    {
        const auto& fe = zone.filter.envelope;
        set(ShapeCtl::filter_attack).value = static_cast<float>(fe.attack_seconds);
        set(ShapeCtl::filter_decay).value = static_cast<float>(fe.decay_seconds);
        set(ShapeCtl::filter_sustain).value = fe.sustain_level;
        set(ShapeCtl::filter_release).value = static_cast<float>(fe.release_seconds);
        set(ShapeCtl::filter_vel).value = zone.filter.env_velocity * 100.0f;
    }

    // The tape (0047, 0050, 0051).
    const bool tape = zone.tape.on;
    set(ShapeCtl::tape_on).on = tape;
    set(ShapeCtl::tape_length).value = static_cast<float>(zone.tape.length_seconds);
    set(ShapeCtl::tape_rewind).value = static_cast<float>(zone.tape.rewind_seconds);
    set(ShapeCtl::tape_mode).index = static_cast<int>(zone.tape.mode);
    for (const auto c : {ShapeCtl::tape_length, ShapeCtl::tape_rewind, ShapeCtl::tape_mode, ShapeCtl::tape_left}) {
        set(c).dim = !tape;
    }
    {
        auto& t = set(ShapeCtl::tape_left).text;
        if (!tape) {
            t = "TAPE OFF";
        } else {
            for (const auto& left : tape_left(heads, zone.tape)) {
                t += left.note + fmt(" %.0f", static_cast<double>(left.fraction) * 100.0) + "\n";
            }
            if (t.empty()) {
                t = "NO NOTE";
            }
        }
    }

    // The filter (0057).
    const bool filter = zone.filter.type != engine::FilterType::off;
    set(ShapeCtl::filter_type).index = static_cast<int>(zone.filter.type);
    set(ShapeCtl::cutoff).value = static_cast<float>(zone.filter.cutoff_hz);
    set(ShapeCtl::reso).value = zone.filter.resonance;
    set(ShapeCtl::filter_env).value = static_cast<float>(zone.filter.env_octaves);
    for (const auto c : {ShapeCtl::cutoff, ShapeCtl::reso, ShapeCtl::filter_env, ShapeCtl::filter_attack,
                         ShapeCtl::filter_decay, ShapeCtl::filter_sustain, ShapeCtl::filter_release,
                         ShapeCtl::filter_vel}) {
        set(c).dim = !filter;
    }

    // A/B (0028, 0029, 0049).
    set(ShapeCtl::balance).value = zone.balance;
    set(ShapeCtl::b_offset).value = static_cast<float>(zone.b_offset_semitones);
    if (!b) {
        set(ShapeCtl::balance).reason = "NO B";
        set(ShapeCtl::b_offset).reason = "NO B";
    }
    // REC / KEEP into A (issue #102, ADR 0127) and B (issue #98, ADR 0121),
    // as SOUND IN's: REC starts and stops (a take running into the other
    // sound stops too: that tile reads STOP, the take's own is lit with its
    // seconds); a KEEP arms, armed it keeps now (the sound of its last press
    // lit); a length that doesn't fit the 30 s is crossed out.
    struct Takes {
        SoundSlot slot;
        ShapeCtl rec;
        std::array<ShapeCtl, 3> keep;
        ShapeCtl load;
        const char* load_text;
    };
    const std::array<Takes, 2> takes{{
        {SoundSlot::a, ShapeCtl::rec_into_a,
         {ShapeCtl::keep_into_a_1, ShapeCtl::keep_into_a_2, ShapeCtl::keep_into_a_4}, ShapeCtl::load_into_a,
         "LOAD A"},
        {SoundSlot::b, ShapeCtl::rec_into_b,
         {ShapeCtl::keep_into_b_1, ShapeCtl::keep_into_b_2, ShapeCtl::keep_into_b_4}, ShapeCtl::load_into_b,
         "LOAD INTO B"},
    }};
    constexpr std::array<std::uint32_t, 3> keep_bars{1, 2, 4};
    for (const auto& tk : takes) {
        const bool own = context.rec_into == tk.slot;
        set(tk.rec).active = context.recording && own;
        set(tk.rec).text = !context.recording ? "REC"
                           : own ? "STOP " + fmt("%.1f", std::floor(context.rec_seconds * 10.0 + 1e-6) / 10.0)
                                 : "STOP";
        for (std::size_t i = 0; i < keep_bars.size(); ++i) {
            auto& k = set(tk.keep[i]);
            k.text = std::to_string(keep_bars[i]);
            k.active = context.keep_armed_bars == keep_bars[i] && context.keep_into == tk.slot;
            if (!context.keep_fits[i]) {
                k.reason = "TOO LONG";
            }
        }
        set(tk.load).text = tk.load_text;
        if (!has_a(zone)) {
            set(tk.rec).reason = "NO SOUND";
            for (const auto c : tk.keep) {
                set(c).reason = "NO SOUND";
            }
            set(tk.load).reason = "NO SOUND";
        }
    }
    return st;
}

// ---------------------------------------------------------------------------
// Edits

engine::SamplerZone set_shape_value(const engine::SamplerZone& zone, ShapeCtl ctl, float value,
                                    const ShapeCtlContext& context)
{
    engine::SamplerZone z = zone;
    const SoundSlot target = target_of(zone, context);
    engine::SamplerSound snd = engine::sound_of(z, target);
    switch (ctl) {
    case ShapeCtl::time_value: {
        if (snd.source == nullptr) {
            return z;
        }
        auto& shape = snd.shape;
        const auto spec = shape_ctl_value_spec(ctl, shape.mode);
        const double v = std::clamp(static_cast<double>(value), static_cast<double>(spec.min),
                                    static_cast<double>(spec.max));
        switch (shape.mode) {
        case engine::TimeMode::speed: shape.speed = v; break;
        case engine::TimeMode::bars: {
            // Whole bars (SHIFT: halves, 0026), at the song's tempo now.
            const double step = context.fine ? 0.5 : 1.0;
            shape.bars = std::max(step, std::round(v / step) * step);
            shape.tempo_bpm = context.tempo_bpm;
            shape.beats_per_bar = context.beats_per_bar;
            break;
        }
        case engine::TimeMode::seconds: shape.seconds = v; break;
        }
        engine::set_sound(z, target, snd);
        return z;
    }
    case ShapeCtl::crossfade:
        snd.loop.crossfade_ms = std::clamp(static_cast<double>(value), 0.0, engine::ZoneLoop::max_crossfade_ms);
        engine::set_sound(z, target, snd);
        return z;
    case ShapeCtl::attack: z.amp.attack_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::decay: z.amp.decay_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::release: z.amp.release_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::sustain: z.amp.sustain_level = std::clamp(value, 0.0f, 1.0f); return z;
    // Issue #152: the filter's envelope and VEL (0-100% -> 0-1).
    case ShapeCtl::filter_attack: z.filter.envelope.attack_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::filter_decay: z.filter.envelope.decay_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::filter_release: z.filter.envelope.release_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::filter_sustain: z.filter.envelope.sustain_level = std::clamp(value, 0.0f, 1.0f); return z;
    case ShapeCtl::filter_vel: z.filter.env_velocity = std::clamp(value / 100.0f, 0.0f, 1.0f); return z;
    case ShapeCtl::tape_length: z.tape.length_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::tape_rewind: z.tape.rewind_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::cutoff:
        z.filter.cutoff_hz = std::clamp(static_cast<double>(value), engine::FilterSettings::min_cutoff_hz,
                                        engine::FilterSettings::max_cutoff_hz);
        return z;
    case ShapeCtl::reso: z.filter.resonance = std::clamp(value, 0.0f, 1.0f); return z;
    case ShapeCtl::filter_env:
        z.filter.env_octaves = std::clamp(static_cast<double>(value), -engine::FilterSettings::max_env_octaves,
                                          engine::FilterSettings::max_env_octaves);
        return z;
    case ShapeCtl::balance: z.balance = std::clamp(value, 0.0f, 1.0f); return z;
    case ShapeCtl::b_offset:
        z.b_offset_semitones = std::clamp(static_cast<int>(std::lround(value)), -engine::SamplerZone::max_b_offset,
                                          engine::SamplerZone::max_b_offset);
        return z;
    default: return z;
    }
}

engine::SamplerZone set_shape_choice(const engine::SamplerZone& zone, ShapeCtl ctl, int index,
                                     const ShapeCtlContext& context)
{
    engine::SamplerZone z = zone;
    const auto count = static_cast<int>(shape_ctl_choices(ctl).size());
    if (count == 0) {
        return z;
    }
    index = std::clamp(index, 0, count - 1);
    switch (ctl) {
    case ShapeCtl::time_mode: {
        const SoundSlot target = target_of(zone, context);
        engine::SamplerSound snd = engine::sound_of(z, target);
        if (snd.source == nullptr) {
            return z;
        }
        // The sound stays as it is: the new mode's value is what it plays now.
        const auto r = engine::read_shape(*snd.source, snd.shape);
        auto& shape = snd.shape;
        shape.mode = static_cast<engine::TimeMode>(index);
        switch (shape.mode) {
        case engine::TimeMode::speed: shape.speed = r.speed; break;
        case engine::TimeMode::bars:
            shape.tempo_bpm = context.tempo_bpm;
            shape.beats_per_bar = std::max<std::uint32_t>(1, context.beats_per_bar);
            shape.bars = r.seconds * shape.tempo_bpm / 60.0 / static_cast<double>(shape.beats_per_bar);
            break;
        case engine::TimeMode::seconds: shape.seconds = r.seconds; break;
        }
        engine::set_sound(z, target, snd);
        return z;
    }
    case ShapeCtl::direction: z.direction = static_cast<engine::PlayDirection>(index); return z;
    case ShapeCtl::tape_mode: z.tape.mode = static_cast<engine::TapeMode>(index); return z;
    case ShapeCtl::filter_type: z.filter.type = static_cast<engine::FilterType>(index); return z;
    default: return z;
    }
}

engine::SamplerZone set_shape_on(const engine::SamplerZone& zone, ShapeCtl ctl, bool on, const ShapeCtlContext& context)
{
    engine::SamplerZone z = zone;
    switch (ctl) {
    case ShapeCtl::loop_on: {
        const SoundSlot target = target_of(zone, context);
        engine::SamplerSound snd = engine::sound_of(z, target);
        const ShapeSound s = shape_sound(zone, target);
        if (!s.present) {
            return z;
        }
        const bool never_set = snd.loop.start == 0 && snd.loop.end < 0;
        if (on && never_set) {
            const double xfade = snd.loop.crossfade_ms;
            snd.loop = engine::default_loop(*s.wave, s.readout, s.snap, s.tempo_bpm, s.beats_per_bar);
            snd.loop.crossfade_ms = xfade;
        }
        snd.loop.on = on;
        engine::set_sound(z, target, snd);
        return z;
    }
    case ShapeCtl::tape_on: z.tape.on = on; return z;
    default: return z;
    }
}

// ---------------------------------------------------------------------------
// Layout

namespace {

struct Section {
    CtlSection id;
    int width = 0;
};

std::array<Section, static_cast<std::size_t>(CtlSection::count)> sections() noexcept
{
    std::array<Section, static_cast<std::size_t>(CtlSection::count)> out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i].id = static_cast<CtlSection>(i);
    }
    for (const auto& s : specs) {
        if (shape_ctl_place_of(s.id)) {
            continue; // a filter tile: in its amp twin's place (issue #152)
        }
        auto& sec = out[static_cast<std::size_t>(s.section)];
        sec.width += (sec.width > 0 ? shape_ctl::item_gap : 0) + s.width;
    }
    return out;
}

// Sections into rows of `width`: the row of each section.
std::array<int, static_cast<std::size_t>(CtlSection::count)> flow(int width, int& rows) noexcept
{
    std::array<int, static_cast<std::size_t>(CtlSection::count)> row_of{};
    int x = 0;
    int row = 0;
    for (const auto& s : sections()) {
        const int need = (x > 0 ? shape_ctl::section_gap : 0) + s.width;
        if (x > 0 && x + need > width) {
            ++row;
            x = 0;
        }
        x += (x > 0 ? shape_ctl::section_gap : 0) + s.width;
        row_of[static_cast<std::size_t>(s.id)] = row;
    }
    rows = row + 1;
    return row_of;
}

} // namespace

int shape_control_rows(int width) noexcept
{
    int rows = 1;
    (void)flow(width, rows);
    return rows;
}

ShapeControlsLayout layout_shape_controls(const Rect& area, int page, EnvView env)
{
    using namespace shape_ctl;
    ShapeControlsLayout l;
    if (area.empty()) {
        return l;
    }
    const int fit = std::max(1, (area.h - top + row_gap) / (row_h + row_gap));
    int rows = 1;
    auto row_of = flow(area.w, rows);
    int width = area.w;
    if (rows > fit) {
        // Pages: a page button at the right, the sections flowed in the rest.
        width = area.w - page_w - item_gap;
        row_of = flow(width, rows);
        l.pages = (rows + fit - 1) / fit;
    }
    l.page = std::clamp(page, 0, l.pages - 1);
    l.rows = std::min(rows - l.page * fit, fit);
    const int first = l.page * fit;
    // Place each control.
    std::array<int, static_cast<std::size_t>(CtlSection::count)> x_of{};
    std::array<bool, static_cast<std::size_t>(CtlSection::count)> started{};
    std::vector<int> row_x(static_cast<std::size_t>(rows), 0);
    for (const auto& s : sections()) {
        const auto i = static_cast<std::size_t>(s.id);
        auto& rx = row_x[static_cast<std::size_t>(row_of[i])];
        x_of[i] = rx + (rx > 0 ? section_gap : 0);
        rx = x_of[i] + s.width;
    }
    for (const auto& spec : specs) {
        const auto sec = static_cast<std::size_t>(spec.section);
        const int row = row_of[sec] - first;
        if (row < 0 || row >= fit || shape_ctl_place_of(spec.id)) {
            continue;
        }
        const int x = x_of[sec] + (started[sec] ? item_gap : 0);
        started[sec] = true;
        x_of[sec] = x + spec.width;
        l.rects[idx(spec.id)] = {area.x + x, area.y + top + row * (row_h + row_gap), spec.width, row_h};
        l.shown[idx(spec.id)] = true;
    }
    // Issue #152: the filter's tiles in the amp's places; each view shows its own.
    for (const auto& spec : specs) {
        if (const auto twin = shape_ctl_place_of(spec.id)) {
            l.rects[idx(spec.id)] = l.rects[idx(*twin)];
            l.shown[idx(spec.id)] = l.shown[idx(*twin)];
        }
    }
    for (const auto& spec : specs) {
        if (!shape_ctl_in_view(spec.id, env)) {
            l.shown[idx(spec.id)] = false;
        }
    }
    if (l.pages > 1) {
        l.page_button = {area.right() - page_w, area.y + top, page_w, row_h};
    }
    return l;
}

// ---------------------------------------------------------------------------
// MIDI learn

std::string shape_action_name(ShapeCtl ctl)
{
    return "shape_" + std::string(shape_ctl_spec(ctl).name);
}

std::string shape_handle_action_name(Handle handle, SoundSlot slot, EnvView env)
{
    std::string s = slot == SoundSlot::b ? "shape_b_" : "shape_a_";
    const bool f = env == EnvView::filter;
    switch (handle) {
    case Handle::start: return s + "start";
    case Handle::end: return s + "end";
    case Handle::loop_start: return s + "loop_start";
    case Handle::loop_end: return s + "loop_end";
    case Handle::attack: return shape_action_name(f ? ShapeCtl::filter_attack : ShapeCtl::attack);
    case Handle::decay: return shape_action_name(f ? ShapeCtl::filter_decay : ShapeCtl::decay);
    case Handle::release: return shape_action_name(f ? ShapeCtl::filter_release : ShapeCtl::release);
    case Handle::none: break;
    }
    return {};
}

std::optional<ShapeAction> parse_shape_action(std::string_view name)
{
    if (name == shape_zoom_action || name == shape_scroll_action) {
        ShapeAction a;
        a.view = name == shape_zoom_action ? ShapeAction::View::zoom : ShapeAction::View::scroll;
        return a;
    }
    if (name == shape_page_action) {
        ShapeAction a;
        a.page = true;
        return a;
    }
    for (const auto& s : specs) {
        if (s.kind != CtlKind::display && name == shape_action_name(s.id)) {
            ShapeAction a;
            a.ctl = s.id;
            return a;
        }
    }
    for (const auto slot : {SoundSlot::a, SoundSlot::b}) {
        for (const auto h : {Handle::start, Handle::end, Handle::loop_start, Handle::loop_end}) {
            if (name == shape_handle_action_name(h, slot)) {
                ShapeAction a;
                a.handle = h;
                a.slot = slot;
                return a;
            }
        }
    }
    return std::nullopt;
}

bool is_shape_value_action(std::string_view name)
{
    const auto a = parse_shape_action(name);
    if (!a || a->page) {
        return false;
    }
    if (a->handle != Handle::none || a->view != ShapeAction::View::none) {
        return true;
    }
    const auto kind = shape_ctl_spec(*a->ctl).kind;
    return kind == CtlKind::tile || kind == CtlKind::slider;
}

engine::SamplerZone set_shape_handle(const engine::SamplerZone& zone, Handle handle, SoundSlot slot, float normal)
{
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present) {
        return zone;
    }
    const double frame = static_cast<double>(std::clamp(normal, 0.0f, 1.0f)) * static_cast<double>(s.frames);
    // Free, like a drag without SHIFT (ADR 0126).
    return drag_handle(zone, slot, handle, frame, static_cast<double>(zone.amp.sustain_level), false);
}

std::optional<float> shape_handle_normal(const engine::SamplerZone& zone, Handle handle, SoundSlot slot)
{
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present || s.frames <= 0) {
        return std::nullopt;
    }
    std::int64_t frame = 0;
    switch (handle) {
    case Handle::start: frame = s.start; break;
    case Handle::end: frame = s.end; break;
    case Handle::loop_start: frame = s.loop_start; break;
    case Handle::loop_end: frame = s.loop_end; break;
    default: return std::nullopt;
    }
    return std::clamp(static_cast<float>(static_cast<double>(frame) / static_cast<double>(s.frames)), 0.0f, 1.0f);
}

} // namespace pun::ui
