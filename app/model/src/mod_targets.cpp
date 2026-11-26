#include <pun/ui/mod_targets.hpp>

#include <pun/engine/effect.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/return_delay.hpp>
#include <pun/engine/return_reverb.hpp>
#include <pun/engine/track_compressor.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <span>
#include <string_view>

namespace pun::ui {

namespace {

using engine::ModAddress;
using engine::ModDomain;
using engine::ModType;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

bool hit(const Rect& r, int x, int y) noexcept
{
    return !r.empty() && x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}

std::string two(unsigned n) // "05", "12"
{
    char b[16];
    std::snprintf(b, sizeof b, "%02u", n);
    return b;
}

std::string track_prefix(const ModAddress& a, bool sel)
{
    return sel ? std::string("SEL") : "T" + two(static_cast<unsigned>(a.track) + 1);
}

std::string_view pick(std::span<const std::string_view> names, std::size_t i)
{
    return i < names.size() ? names[i] : std::string_view{};
}

std::string param_number(std::size_t param)
{
    return "P" + std::to_string(param + 1);
}

std::string upper(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

constexpr std::array<std::string_view, engine::sound_param_count> sound_names{
    "CUTOFF", "RESO", "F ENV", "ATTACK", "DECAY", "SUSTAIN", "RELEASE", "A/B BAL", "B OFFSET",
    // the filter envelope (ADR 0174)
    "F ATTACK", "F DECAY", "F SUSTAIN", "F RELEASE", "F VEL"};
constexpr std::array<std::string_view, engine::channel_param_count> channel_names{"LEVEL", "PAN", "SEND A", "SEND B"};
constexpr std::array<std::string_view, engine::comp_param_count> comp_names{"THRESH", "RATIO",  "ATTACK",
                                                                            "RELEASE", "MAKEUP", "KNEE"};
// TRACK FX by type, by parameter index (effect.hpp).
constexpr std::array<std::string_view, 3> pass_names{"GAIN", "OFFSET", "TAIL"};
constexpr std::array<std::string_view, 8> tremolo_names{"RATE MODE", "DIVISION", "FEEL", "RATE",
                                                        "DEPTH",     "SHAPE",    "PHASE", "LAUNCH"};
constexpr std::array<std::string_view, 5> distortion_names{"DRIVE", "TONE", "TYPE", "AUTO GAIN", "OUTPUT"};
constexpr std::array<std::string_view, 3> bitcrusher_names{"BITS", "DOWNSMP", "DITHER"};
constexpr std::array<std::string_view, 4> filter_names{"MODE", "CUTOFF", "RESO", "SLOPE"};
// MIDI FX by type (midi_fx.hpp).
constexpr std::array<std::string_view, 7> arp_names{"MODE", "DIVISION", "FEEL", "OCTAVES", "GATE", "SWING", "LATCH"};
constexpr std::array<std::string_view, 8> chord_names{"SHAPE",      "INVERSION", "VOICING",  "STRUM",
                                                      "STRUM SYNC", "STRUM DIR", "VEL TILT", "CUSTOM"};
constexpr std::array<std::string_view, 2> offset_names{"OFFSET", "MODE"};
constexpr std::array<std::string_view, 2> mfx_pass_names{"TRANSPOSE", "DELAY"};
// The returns and the master.
constexpr std::array<std::string_view, engine::delay_param_count> delay_names{
    "TIME MODE", "DIVISION", "FEEL", "TIME", "FDBK", "HP", "LP", "MIX", "PING", "TAIL"};
constexpr std::array<std::string_view, engine::reverb_param_count> reverb_names{"SIZE",  "DECAY",  "PRE", "DAMP",
                                                                                "WIDTH", "FREEZE", "TAIL"};
constexpr std::array<std::string_view, 3> limit_names{"CEILING", "RELEASE", "LOOKAHEAD"};

std::string track_fx_param_name(engine::EffectType type, std::size_t param)
{
    using engine::EffectType;
    if (param == engine::track_fx_mix_param) {
        return "MIX";
    }
    std::string_view n;
    switch (type) {
    case EffectType::pass_through: n = pick(pass_names, param); break;
    case EffectType::tremolo: n = pick(tremolo_names, param); break;
    case EffectType::distortion: n = pick(distortion_names, param); break;
    case EffectType::bitcrusher: n = pick(bitcrusher_names, param); break;
    case EffectType::filter: n = pick(filter_names, param); break;
    case EffectType::none: break;
    }
    return n.empty() ? param_number(param) : std::string(n);
}

std::string midi_fx_param_name(engine::MidiFxType type, std::size_t param)
{
    using engine::MidiFxType;
    std::string_view n;
    switch (type) {
    case MidiFxType::arp: n = pick(arp_names, param); break;
    case MidiFxType::chord: n = pick(chord_names, param); break;
    case MidiFxType::offset: n = pick(offset_names, param); break;
    case MidiFxType::pass_through: n = pick(mfx_pass_names, param); break;
    case MidiFxType::none: break;
    }
    return n.empty() ? param_number(param) : std::string(n);
}

// A modulator setting's name: its control's label in the editor (issue
// #121-#123): "RATE", "SMOOTH", "ATTACK", "STEP 3".
std::string modulator_setting_name(ModType type, std::size_t setting)
{
    if (type == ModType::none) {
        return "S" + std::to_string(setting + 1);
    }
    if (type == ModType::step && setting >= engine::step_value_setting(0) &&
        setting < engine::step_value_setting(engine::step_max_count)) {
        return "STEP " + std::to_string(setting - engine::step_value_setting(0) + 1);
    }
    if (type == ModType::lfo && (setting == at(engine::LfoSetting::free_hz) || setting == at(engine::LfoSetting::division))) {
        return "RATE"; // synced or FREE
    }
    const auto s = engine::default_modulator_settings(type);
    const auto find = [&](std::span<const ModCtl> ctls) -> std::string {
        for (const auto c : ctls) {
            if (mod_ctl_setting(c, s) == setting) {
                return upper(mod_ctl_label(c));
            }
        }
        return {};
    };
    auto n = find(mod_type_knobs(type));
    if (n.empty()) {
        n = find(mod_type_choices(type));
    }
    return n.empty() ? "S" + std::to_string(setting + 1) : n;
}

// How a target's value reads.
enum class Fmt : std::uint8_t { plain, db, hz, ms, seconds, pct, pan, oct, st, deg, ratio, bits, times, tilt, tone };

Fmt fmt_of(const ModAddress& a, std::uint8_t kind) noexcept
{
    switch (a.domain) {
    case ModDomain::channel: return a.param == at(engine::ChannelParam::pan) ? Fmt::pan : Fmt::db;
    case ModDomain::sound:
        switch (static_cast<engine::SoundParam>(a.param)) {
        case engine::SoundParam::cutoff: return Fmt::hz;
        case engine::SoundParam::filter_env: return Fmt::oct;
        case engine::SoundParam::attack:
        case engine::SoundParam::decay:
        case engine::SoundParam::release:
        case engine::SoundParam::filter_attack:
        case engine::SoundParam::filter_decay:
        case engine::SoundParam::filter_release: return Fmt::seconds;
        case engine::SoundParam::b_offset: return Fmt::st;
        default: return Fmt::pct;
        }
    case ModDomain::track_fx: {
        using engine::EffectType;
        if (a.param == engine::track_fx_mix_param) {
            return Fmt::pct;
        }
        switch (static_cast<EffectType>(kind)) {
        case EffectType::tremolo:
            return a.param == engine::TremoloEffect::free_hz        ? Fmt::hz
                   : a.param == engine::TremoloEffect::stereo_phase ? Fmt::deg
                                                                    : Fmt::pct;
        case EffectType::distortion: return a.param == engine::DistortionEffect::tone ? Fmt::tone : Fmt::db;
        case EffectType::bitcrusher: return a.param == engine::BitcrusherEffect::bits ? Fmt::bits : Fmt::times;
        case EffectType::filter: return a.param == engine::FilterEffect::cutoff ? Fmt::hz : Fmt::pct;
        default: return Fmt::plain;
        }
    }
    case ModDomain::midi_fx: {
        using engine::MidiFxType;
        switch (static_cast<MidiFxType>(kind)) {
        case MidiFxType::arp: return Fmt::pct; // gate, swing
        case MidiFxType::chord: return a.param == engine::ChorderMidiEffect::strum ? Fmt::ms : Fmt::tilt;
        case MidiFxType::offset:
        case MidiFxType::pass_through: return Fmt::st;
        default: return Fmt::plain;
        }
    }
    case ModDomain::track_comp:
    case ModDomain::master:
        if (a.domain == ModDomain::master && a.slot == engine::master_level_slot) {
            return Fmt::db;
        }
        if (a.domain == ModDomain::master && a.slot == engine::master_limit_slot) {
            return a.param == at(engine::LimitParam::ceiling) ? Fmt::db : Fmt::ms;
        }
        switch (static_cast<engine::CompParam>(a.param)) {
        case engine::CompParam::ratio: return Fmt::ratio;
        case engine::CompParam::attack:
        case engine::CompParam::release: return Fmt::ms;
        default: return Fmt::db;
        }
    case ModDomain::returns:
        if (a.param == engine::return_level_param) {
            return Fmt::db;
        }
        if (a.slot == 0) {
            switch (static_cast<engine::DelayParam>(a.param)) {
            case engine::DelayParam::free_ms: return Fmt::ms;
            case engine::DelayParam::hp_hz:
            case engine::DelayParam::lp_hz: return Fmt::hz;
            default: return Fmt::pct;
            }
        }
        switch (static_cast<engine::ReverbParam>(a.param)) {
        case engine::ReverbParam::decay: return Fmt::seconds;
        case engine::ReverbParam::pre_delay: return Fmt::ms;
        default: return Fmt::pct;
        }
    case ModDomain::modulator: {
        const auto type = static_cast<ModType>(kind);
        if (type == ModType::lfo) {
            return a.param == at(engine::LfoSetting::free_hz) ? Fmt::hz : Fmt::deg;
        }
        if (type == ModType::note && (a.param == at(engine::NoteSetting::low) || a.param == at(engine::NoteSetting::high))) {
            return Fmt::plain;
        }
        const auto* spec = engine::modulator_setting_mod_spec(type, a.param);
        return spec != nullptr && spec->curve == engine::ModCurve::log ? Fmt::ms : Fmt::pct; // times / 0..1
    }
    }
    return Fmt::plain;
}

std::string format(Fmt f, float v)
{
    char b[32];
    const double d = static_cast<double>(v);
    switch (f) {
    case Fmt::db:
        if (!std::isfinite(v) || v <= -60.0f) {
            return "-INF";
        }
        std::snprintf(b, sizeof b, v > 0.05f ? "+%.1f DB" : "%.1f DB", d);
        break;
    case Fmt::hz:
        if (v >= 10000.0f) {
            std::snprintf(b, sizeof b, "%.1fK HZ", d / 1000.0);
        } else if (v >= 1000.0f) {
            std::snprintf(b, sizeof b, "%.2fK HZ", d / 1000.0);
        } else if (v >= 100.0f) {
            std::snprintf(b, sizeof b, "%.0f HZ", d);
        } else if (v >= 10.0f) {
            std::snprintf(b, sizeof b, "%.1f HZ", d);
        } else {
            std::snprintf(b, sizeof b, "%.2f HZ", d);
        }
        break;
    case Fmt::tone: return format(Fmt::hz, 500.0f * std::pow(40.0f, std::clamp(v, 0.0f, 1.0f)));
    case Fmt::seconds: return format(Fmt::ms, v * 1000.0f);
    case Fmt::ms:
        if (v >= 1000.0f) {
            std::snprintf(b, sizeof b, "%.2f S", d / 1000.0);
        } else if (v >= 10.0f) {
            std::snprintf(b, sizeof b, "%.0f MS", d);
        } else {
            std::snprintf(b, sizeof b, "%.1f MS", d);
        }
        break;
    case Fmt::pct: std::snprintf(b, sizeof b, "%d%%", static_cast<int>(std::lround(d * 100.0))); break;
    case Fmt::pan: {
        const int p = static_cast<int>(std::lround(d * 100.0));
        if (p == 0) {
            return "C";
        }
        std::snprintf(b, sizeof b, p < 0 ? "L%d" : "R%d", std::abs(p));
        break;
    }
    case Fmt::oct: std::snprintf(b, sizeof b, "%+.1f OCT", d); break;
    case Fmt::st: std::snprintf(b, sizeof b, "%+d ST", static_cast<int>(std::lround(d))); break;
    case Fmt::deg: std::snprintf(b, sizeof b, "%.0f DEG", d); break;
    case Fmt::ratio: std::snprintf(b, sizeof b, "%.1f:1", d); break;
    case Fmt::bits: std::snprintf(b, sizeof b, "%d BIT", static_cast<int>(std::lround(d))); break;
    case Fmt::times: std::snprintf(b, sizeof b, "%.1fX", d); break;
    case Fmt::tilt: std::snprintf(b, sizeof b, "%+.2f", d); break;
    case Fmt::plain: std::snprintf(b, sizeof b, std::abs(v) >= 10.0f ? "%.0f" : "%.2f", d); break;
    }
    return b;
}

// The readout's entry, else the context's: where a SEL target acts.
ModAddress resolved_of(const engine::ModAssignment& a, const ModTargetContext& c)
{
    ModAddress r = a.target;
    if (a.follow_selected && mod_target_per_track(a.target)) {
        r.track = static_cast<std::uint8_t>(c.selected_track);
    }
    return r;
}

// The n-th assignment of a modulator in bank order.
std::optional<engine::ModAssignment> nth(const ViewModel& model, std::size_t modulator, std::size_t row)
{
    std::size_t k = 0;
    for (const auto& a : model.modulators().list) {
        if (a.modulator == modulator) {
            if (k == row) {
                return a;
            }
            ++k;
        }
    }
    return std::nullopt;
}

} // namespace

// ---------------------------------------------------------------------------
// Names and values

bool mod_target_per_track(const ModAddress& address) noexcept
{
    return engine::mod_domain_layout(address.domain).per_track;
}

std::string mod_target_name(const ModAddress& a, std::uint8_t kind, bool follow_selected)
{
    const bool sel = follow_selected && mod_target_per_track(a);
    switch (a.domain) {
    case ModDomain::sound: {
        const auto n = pick(sound_names, a.param);
        return track_prefix(a, sel) + " " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::channel: {
        const auto n = pick(channel_names, a.param);
        return track_prefix(a, sel) + " " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::track_fx:
        return track_prefix(a, sel) + " FX" + std::to_string(a.slot + 1) + " " +
               track_fx_param_name(static_cast<engine::EffectType>(kind), a.param);
    case ModDomain::midi_fx:
        return track_prefix(a, sel) + " MFX" + std::to_string(a.slot + 1) + " " +
               midi_fx_param_name(static_cast<engine::MidiFxType>(kind), a.param);
    case ModDomain::track_comp: {
        const auto n = pick(comp_names, a.param);
        return track_prefix(a, sel) + " COMP " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::returns: {
        if (a.param == engine::return_level_param) {
            return a.slot == 0 ? "RET A LEVEL" : "RET B LEVEL";
        }
        const auto n = a.slot == 0 ? pick(delay_names, a.param) : pick(reverb_names, a.param);
        return std::string(a.slot == 0 ? "DELAY " : "REVERB ") + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::master: {
        if (a.slot == engine::master_level_slot) {
            return "MASTER LEVEL";
        }
        if (a.slot == engine::master_limit_slot) {
            const auto n = pick(limit_names, a.param);
            return "LIMIT " + (n.empty() ? param_number(a.param) : std::string(n));
        }
        const auto n = pick(comp_names, a.param);
        return "MST COMP " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::modulator:
        return "M" + two(static_cast<unsigned>(a.slot) + 1) + " " + modulator_setting_name(static_cast<ModType>(kind), a.param);
    }
    return {};
}

std::string mod_target_value_text(const ModAddress& address, std::uint8_t kind, float unit)
{
    if (engine::mod_target_spec(address, kind) == nullptr || !(unit == unit)) {
        return {};
    }
    const float v = engine::mod_display_value(address, kind, std::clamp(unit, 0.0f, 1.0f));
    if (v != v) {
        return {};
    }
    return format(fmt_of(address, kind), v);
}

// ---------------------------------------------------------------------------
// Depth

float mod_depth_normal(float depth) noexcept
{
    return (std::clamp(depth, -1.0f, 1.0f) + 1.0f) * 0.5f;
}

float mod_depth_from_normal(float normal) noexcept
{
    const float d = std::clamp(normal, 0.0f, 1.0f) * 2.0f - 1.0f;
    return static_cast<float>(std::lround(d * 100.0f)) / 100.0f;
}

std::string mod_depth_text(float depth)
{
    const int p = static_cast<int>(std::lround(std::clamp(depth, -1.0f, 1.0f) * 100.0f));
    char b[16];
    std::snprintf(b, sizeof b, p > 0 ? "+%d%%" : "%d%%", p);
    return b;
}

// ---------------------------------------------------------------------------
// Rows

ModTargetRow mod_target_row(const engine::ModAssignment& a, const engine::ModAssignmentReadout* readout, std::uint8_t kind,
                            const ModTargetContext& context)
{
    ModTargetRow r;
    r.assignment = a;
    r.kind = readout != nullptr ? readout->kind : kind;
    r.per_track = mod_target_per_track(a.target);
    r.name = mod_target_name(a.target, r.kind, a.follow_selected);
    const ModAddress resolved = readout != nullptr ? readout->resolved : resolved_of(a, context);
    switch (a.target.domain) {
    case ModDomain::returns: r.stripe = ModStripe::returns; break;
    case ModDomain::master: r.stripe = ModStripe::master; break;
    case ModDomain::modulator: r.stripe = ModStripe::modulator; break;
    default: r.stripe = ModStripe::track; break;
    }
    r.track = r.per_track ? resolved.track : 0;
    // Why it adds nothing (ADR 0143, 0147): what the slot holds, the track.
    const auto* spec = engine::mod_target_spec(resolved, r.kind);
    const bool slotted = a.target.domain == ModDomain::track_fx || a.target.domain == ModDomain::midi_fx ||
                         a.target.domain == ModDomain::modulator;
    if (r.per_track && resolved.track >= context.track_count) {
        r.reason = "NO TRACK";
    } else if (slotted && r.kind == 0) {
        r.reason = "EMPTY SLOT";
    } else if (spec == nullptr) {
        r.reason = "CHOICE";
    } else if (readout != nullptr && !readout->active) {
        r.reason = a.target.domain == ModDomain::sound ? "NO SOUND" : "OFF";
    }
    r.active = r.reason.empty();
    if (readout != nullptr && readout->active) {
        r.known = true;
        r.value = mod_target_value_text(resolved, r.kind, readout->value);
    }
    return r;
}

const engine::ModAssignmentReadout* find_mod_readout(const ViewModel::ModulatorsView& view,
                                                     const engine::ModAssignment& a) noexcept
{
    for (const auto& e : view.readouts) {
        if (e.modulator == a.modulator && e.target == a.target && e.follow_selected == a.follow_selected) {
            return &e;
        }
    }
    return nullptr;
}

std::vector<engine::ModAssignment> mod_assignments_of(const ViewModel::ModulatorsView& view, std::size_t modulator)
{
    std::vector<engine::ModAssignment> out;
    for (const auto& a : view.list) {
        if (a.modulator == modulator) {
            out.push_back(a);
        }
    }
    return out;
}

std::vector<ModTargetRow> mod_target_rows(const ViewModel& model, std::size_t modulator)
{
    const auto& v = model.modulators();
    ModTargetContext c;
    c.track_count = model.mod_track_count();
    c.selected_track = model.mod_selected_track();
    std::vector<ModTargetRow> rows;
    for (const auto& a : v.list) {
        if (a.modulator != modulator) {
            continue;
        }
        const auto* r = find_mod_readout(v, a);
        const std::uint8_t kind = r != nullptr ? r->kind : model.mod_target_kind(resolved_of(a, c));
        rows.push_back(mod_target_row(a, r, kind, c));
    }
    return rows;
}

// ---------------------------------------------------------------------------
// Writes

bool set_mod_target_depth(ViewModel& model, std::size_t modulator, std::size_t row, float depth)
{
    auto a = nth(model, modulator, row);
    if (!a || !(depth == depth)) {
        return false;
    }
    const float d = std::clamp(depth, -1.0f, 1.0f);
    if (a->depth == d) {
        return true;
    }
    a->depth = d;
    return model.assign_modulation(*a);
}

bool toggle_mod_target_polarity(ViewModel& model, std::size_t modulator, std::size_t row)
{
    auto a = nth(model, modulator, row);
    if (!a) {
        return false;
    }
    a->polarity = a->polarity == engine::ModPolarity::bi ? engine::ModPolarity::uni : engine::ModPolarity::bi;
    return model.assign_modulation(*a);
}

bool toggle_mod_target_sel(ViewModel& model, std::size_t modulator, std::size_t row)
{
    const auto a = nth(model, modulator, row);
    if (!a || !mod_target_per_track(a->target)) {
        return false;
    }
    auto b = *a;
    b.follow_selected = !a->follow_selected;
    for (const auto& e : model.modulators().list) {
        if (e.modulator == b.modulator && e.target == b.target && e.follow_selected == b.follow_selected) {
            return false; // that one is there already
        }
    }
    if (model.assign_modulation(b)) {
        return model.remove_modulation(a->modulator, a->target, a->follow_selected);
    }
    // The bank is full: make room first, and put the old one back on a refusal.
    if (!model.remove_modulation(a->modulator, a->target, a->follow_selected)) {
        return false;
    }
    if (model.assign_modulation(b)) {
        return true;
    }
    (void)model.assign_modulation(*a);
    return false;
}

bool remove_mod_target(ViewModel& model, std::size_t modulator, std::size_t row)
{
    const auto a = nth(model, modulator, row);
    return a && model.remove_modulation(a->modulator, a->target, a->follow_selected);
}

bool perform_mod_target_value(ViewModel& model, const ModulatorsUi& ui, const ModAction& action, float normal)
{
    if (action.kind != ModAction::Kind::target || !(normal == normal)) {
        return false;
    }
    return set_mod_target_depth(model, ui.selected(), action.row, mod_depth_from_normal(normal));
}

std::optional<float> mod_target_normal(const ViewModel& model, const ModulatorsUi& ui, const ModAction& action)
{
    if (action.kind != ModAction::Kind::target) {
        return std::nullopt;
    }
    const auto a = nth(model, ui.selected(), action.row);
    if (!a) {
        return std::nullopt;
    }
    return mod_depth_normal(a->depth);
}

// ---------------------------------------------------------------------------
// Layout

ModTargetListLayout layout_mod_target_list(const Rect& area)
{
    using namespace mod_targets;
    ModTargetListLayout L;
    L.area = area;
    if (area.empty()) {
        return L;
    }
    L.head = {area.x, area.y, area.w, std::min(head_h, area.h)};
    L.pager = {area.right() - std::min(pager_w, area.w / 2), area.y, std::min(pager_w, area.w / 2), L.head.h};
    const int body = area.h - L.head.h;
    L.fit = body > 0 ? std::min(static_cast<std::size_t>(body / row_h), max_rows) : 0;
    for (std::size_t i = 0; i < L.fit; ++i) {
        L.row[i] = {area.x, L.head.bottom() + static_cast<int>(i) * row_h, area.w, row_h};
    }
    return L;
}

ModTargetRowLayout layout_mod_target_row(const Rect& row, bool sel)
{
    using namespace mod_targets;
    ModTargetRowLayout L;
    if (row.empty()) {
        return L;
    }
    const int y = row.y + 1;
    const int h = row.h - 2; // a 1 px line between rows
    L.stripe = {row.x, y, stripe_w, h};
    int x = row.right();
    L.bin = {x - toggle_w, y, toggle_w, h};
    x = L.bin.x - gap;
    if (sel) {
        L.sel = {x - toggle_w, y, toggle_w, h};
        x = L.sel.x - gap;
    }
    L.polarity = {x - toggle_w, y, toggle_w, h};
    x = L.polarity.x - gap;
    const int sx = L.stripe.right() + 4;
    L.slider = {sx, y, std::max(0, x - sx - 2), h};
    L.text = {L.slider.x, y, L.slider.w, std::min(text_h, h)};
    L.bar = {L.slider.x, L.text.bottom() + 2, L.slider.w, std::max(0, L.slider.bottom() - L.text.bottom() - 4)};
    L.check = L.bin;
    L.cross = sel ? L.sel : L.polarity;
    return L;
}

ModRowZone mod_target_row_zone(const ModTargetRowLayout& r, bool armed, int x, int y) noexcept
{
    if (armed) {
        if (hit(r.check, x, y)) {
            return ModRowZone::check;
        }
        if (hit(r.cross, x, y)) {
            return ModRowZone::cross;
        }
    }
    if (hit(r.bin, x, y)) {
        return ModRowZone::bin;
    }
    if (!r.sel.empty() && hit(r.sel, x, y)) {
        return ModRowZone::sel;
    }
    if (hit(r.polarity, x, y)) {
        return ModRowZone::polarity;
    }
    if (hit(r.slider, x, y) || hit(r.stripe, x, y)) {
        return ModRowZone::slider;
    }
    return ModRowZone::none;
}

bool mod_target_sel_shown(BottomHeight height, const ModTargetRow& row) noexcept
{
    return height == BottomHeight::grown && row.per_track;
}

std::string mod_target_pager_text(std::size_t first, std::size_t fit, std::size_t count)
{
    if (fit == 0 || count <= fit) {
        return {};
    }
    const std::size_t last = std::min(first + fit, count);
    return std::to_string(first + 1) + "-" + std::to_string(last) + " OF " + std::to_string(count);
}

void ModTargetBin::arm(std::size_t row, double now_ms) noexcept
{
    del_.reset();
    del_.tap_bin(now_ms);
    row_ = row;
}

bool ModTargetBin::confirm(std::size_t row, double now_ms) noexcept
{
    if (!armed() || row != row_) {
        return false;
    }
    const bool deleted = del_.tap_confirm(now_ms);
    del_.reset();
    return deleted;
}

// ---------------------------------------------------------------------------
// Debug

void demo_mod_readouts(ViewModel::ModulatorsView& view, const std::function<std::uint8_t(const ModAddress&)>& kind,
                       std::size_t selected_track, const DemoModBase& base_of)
{
    view.readouts.clear();
    for (const auto& a : view.list) {
        engine::ModAssignmentReadout e;
        e.target = a.target;
        e.resolved = a.target;
        if (a.follow_selected && mod_target_per_track(a.target)) {
            e.resolved.track = static_cast<std::uint8_t>(selected_track);
        }
        e.modulator = a.modulator;
        e.follow_selected = a.follow_selected;
        e.depth = a.depth;
        e.polarity = a.polarity;
        e.kind = kind ? kind(e.resolved) : std::uint8_t{0};
        const bool slot_empty = (a.target.domain == ModDomain::track_fx || a.target.domain == ModDomain::midi_fx ||
                                 a.target.domain == ModDomain::modulator) &&
                                e.kind == 0;
        e.active = !slot_empty && engine::mod_target_spec(e.resolved, e.kind) != nullptr;
        if (!e.active) {
            view.readouts.push_back(e);
            continue;
        }
        // A base from the address (stable), the modulator's output added.
        const unsigned h = static_cast<unsigned>(a.target.domain) * 37u + a.target.track * 11u + a.target.slot * 5u +
                           a.target.param * 3u;
        e.base = 0.25f + static_cast<float>(h % 50u) / 100.0f;
        if (base_of) {
            if (const auto b = base_of(e.resolved, e.kind)) {
                e.base = std::clamp(*b, 0.0f, 1.0f);
            }
        }
        const bool on = a.modulator < engine::modulator_count && view.sounding[a.modulator];
        const float out = a.modulator < engine::modulator_count ? view.output[a.modulator] : 0.0f;
        const bool bi = a.polarity == engine::ModPolarity::bi;
        e.contribution = on ? a.depth * (bi ? 2.0f * out - 1.0f : out) : 0.0f;
        e.value = std::clamp(e.base + e.contribution, 0.0f, 1.0f);
        const float from = a.depth * (bi ? -1.0f : 0.0f);
        const float lo = e.base + std::min(from, a.depth);
        const float hi = e.base + std::max(from, a.depth);
        e.lo = std::clamp(lo, 0.0f, 1.0f);
        e.hi = std::clamp(hi, 0.0f, 1.0f);
        e.lo_clipped = lo < 0.0f;
        e.hi_clipped = hi > 1.0f;
        view.readouts.push_back(e);
    }
    // Several on one target add, then clamp (0064).
    for (auto& e : view.readouts) {
        if (!e.active) {
            continue;
        }
        float sum = 0.0f;
        for (const auto& o : view.readouts) {
            if (o.active && o.resolved == e.resolved) {
                sum += o.contribution;
            }
        }
        e.value = std::clamp(e.base + sum, 0.0f, 1.0f);
    }
}

} // namespace pun::ui
