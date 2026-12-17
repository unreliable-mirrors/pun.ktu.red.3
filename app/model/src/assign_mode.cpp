// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/assign_mode.hpp>

#include <pun/engine/effect.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/track_fx.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace pun::ui {

namespace {

using engine::CompParam;
using engine::LimitParam;
using engine::ModAddress;
using engine::SoundParam;

std::optional<SoundParam> sound_param_of(ShapeCtl ctl) noexcept
{
    switch (ctl) {
    case ShapeCtl::cutoff: return SoundParam::cutoff;
    case ShapeCtl::reso: return SoundParam::resonance;
    case ShapeCtl::filter_env: return SoundParam::filter_env;
    case ShapeCtl::attack: return SoundParam::attack;
    case ShapeCtl::decay: return SoundParam::decay;
    case ShapeCtl::sustain: return SoundParam::sustain;
    case ShapeCtl::release: return SoundParam::release;
    // Issue #152 (ADR 0174, 0176): the filter envelope's tiles and VEL.
    case ShapeCtl::filter_attack: return SoundParam::filter_attack;
    case ShapeCtl::filter_decay: return SoundParam::filter_decay;
    case ShapeCtl::filter_sustain: return SoundParam::filter_sustain;
    case ShapeCtl::filter_release: return SoundParam::filter_release;
    case ShapeCtl::filter_vel: return SoundParam::filter_vel;
    case ShapeCtl::balance: return SoundParam::balance;
    case ShapeCtl::b_offset: return SoundParam::b_offset;
    case ShapeCtl::vari: return SoundParam::vari; // issue #297 (ADR 0340)
    // Issue #169 (ADR 0191, 0196): an oscillator's OCT and cents, per sound.
    case ShapeCtl::a_oct: return SoundParam::a_oct;
    case ShapeCtl::a_cents: return SoundParam::a_cents;
    case ShapeCtl::b_oct: return SoundParam::b_oct;
    case ShapeCtl::b_cents: return SoundParam::b_cents;
    // Issue #171 (ADR 0192, 0198): the FM row, the FM envelope's tiles and VEL.
    case ShapeCtl::fm_ratio: return SoundParam::fm_ratio;
    case ShapeCtl::fm_fine: return SoundParam::fm_fine;
    case ShapeCtl::fm_amount: return SoundParam::fm_amount;
    case ShapeCtl::fm_feedback: return SoundParam::fm_feedback;
    case ShapeCtl::fm_attack: return SoundParam::fm_attack;
    case ShapeCtl::fm_decay: return SoundParam::fm_decay;
    case ShapeCtl::fm_sustain: return SoundParam::fm_sustain;
    case ShapeCtl::fm_release: return SoundParam::fm_release;
    case ShapeCtl::fm_vel: return SoundParam::fm_vel;
    // Issue #334 (ADR 0367): the pitch envelope.
    case ShapeCtl::pitch_env: return SoundParam::pitch_env;
    case ShapeCtl::pitch_decay: return SoundParam::pitch_decay;
    // Issue #423 (ADR 0434): a SPEECH sound's WORDS and DIRECTION (mod_target_of
    // checks the sound).
    case ShapeCtl::speech_words: return SoundParam::speech_words;
    case ShapeCtl::direction: return SoundParam::speech_direction;
    default: break;
    }
    return std::nullopt;
}

std::optional<ModAddress> master_target(MasterCtl ctl)
{
    switch (ctl) {
    case MasterCtl::comp_thresh: return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(CompParam::threshold));
    case MasterCtl::comp_ratio: return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(CompParam::ratio));
    case MasterCtl::comp_makeup: return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(CompParam::makeup));
    case MasterCtl::comp_attack: return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(CompParam::attack));
    case MasterCtl::comp_release: return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(CompParam::release));
    case MasterCtl::comp_knee: return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(CompParam::knee));
    case MasterCtl::limit_ceiling: return engine::master_address(engine::master_limit_slot, static_cast<std::size_t>(LimitParam::ceiling));
    case MasterCtl::limit_release: return engine::master_address(engine::master_limit_slot, static_cast<std::size_t>(LimitParam::release));
    case MasterCtl::level: return engine::master_address(engine::master_level_slot, 0);
    default: break; // Lookahead (the latency), the CUE, the click
    }
    return std::nullopt;
}

// The one parameter a write list goes to.
template <typename Writes>
std::optional<std::size_t> single_param(const Writes& writes)
{
    if (writes.size() != 1) {
        return std::nullopt;
    }
    return writes.front().first;
}

std::optional<ModAddress> track_fx_target(const ViewModel& model, const TrackFxAction& a, std::size_t track)
{
    if (a.kind == TrackFxAction::Kind::end_knob) {
        switch (a.knob) {
        case EndCtl::level: return engine::channel_address(track, engine::ChannelParam::level);
        case EndCtl::pan: return engine::channel_address(track, engine::ChannelParam::pan);
        case EndCtl::count: return std::nullopt;
        default: return engine::track_comp_address(track, static_cast<std::size_t>(comp_param_of(a.knob)));
        }
    }
    if (a.kind != TrackFxAction::Kind::fx_control || a.slot >= engine::track_fx_mod_slots) {
        return std::nullopt;
    }
    const auto& view = model.track_fx();
    const auto chain = view.track == track ? view.chain : model.track_fx_of(track).chain;
    const auto& slot = chain.slots[a.slot];
    const auto ctl = track_fx_control_index(slot.type, a.key);
    if (!ctl || track_fx_controls(slot.type)[*ctl].kind != TfxCtlKind::tile) {
        return std::nullopt;
    }
    if (track_fx_ctl_state(slot, *ctl).dim) {
        return std::nullopt; // not in use: Phase in Rate MOD (issue #305)
    }
    const auto spec = track_fx_ctl_value_spec(slot, *ctl);
    const auto param = single_param(track_fx_set_value(slot, *ctl, spec.min));
    if (!param) {
        return std::nullopt;
    }
    if (*param != mix_index && engine::effect_mod_spec(slot.type, *param) == nullptr) {
        return std::nullopt;
    }
    return engine::track_fx_address(track, a.slot, *param == mix_index ? engine::track_fx_mix_param : *param);
}

std::optional<ModAddress> midi_fx_target(const ViewModel& model, const MidiFxAction& a, std::size_t track)
{
    if (a.kind != MidiFxAction::Kind::control || a.slot >= engine::midi_fx_mod_slots) {
        return std::nullopt;
    }
    const auto& view = model.midi_fx();
    const auto chain = view.track == track ? view.chain : model.track_midi_fx(track);
    const auto type = chain.slots[a.slot].type;
    const auto ctl = midi_fx_control_index(type, a.key);
    if (!ctl || midi_fx_controls(type)[*ctl].kind != FxCtlKind::tile) {
        return std::nullopt;
    }
    if (type == engine::MidiFxType::arp && midi_fx_ctl_state(type, *ctl, chain.slots[a.slot].params).dim) {
        return std::nullopt; // not in use: Gate and Swing in Rate MOD (issue #306)
    }
    const auto param = single_param(midi_fx_set_value(type, *ctl, midi_fx_ctl_value_spec(type, *ctl).min));
    if (!param || engine::midi_fx_mod_spec(type, *param) == nullptr) {
        return std::nullopt;
    }
    return engine::midi_fx_address(track, a.slot, *param);
}

std::optional<ModAddress> modulator_target(const ViewModel& model, const ModAction& a)
{
    if (a.modulator >= engine::modulator_count) {
        return std::nullopt;
    }
    const auto& s = model.modulators().settings[a.modulator];
    std::size_t setting = 0;
    if (a.kind == ModAction::Kind::ctl) {
        if (a.ctl >= ModCtl::count || !mod_ctl_fits(a.ctl, s.type)) {
            return std::nullopt;
        }
        setting = mod_ctl_setting(a.ctl, s);
        // A choice is no target, except STEP's Length (issue #301).
        if (mod_ctl_is_choice(a.ctl) && setting != engine::modulator_length_setting(s.type)) {
            return std::nullopt;
        }
    } else if (a.kind == ModAction::Kind::step) {
        if (s.type != engine::ModType::step || a.step >= step_count_of(s)) {
            return std::nullopt;
        }
        setting = engine::step_value_setting(a.step);
    } else {
        return std::nullopt;
    }
    if (engine::modulator_setting_mod_spec(s.type, setting) == nullptr) {
        return std::nullopt;
    }
    return engine::modulator_setting_address(a.modulator, setting);
}

std::string two_digits(std::size_t n)
{
    return (n < 10 ? "0" : "") + std::to_string(n);
}

} // namespace

std::optional<ModAddress> mod_target_of(const ViewModel& model, std::string_view action)
{
    const std::size_t selected = model.state().selected;
    std::optional<ModAddress> target;
    if (action.starts_with("shape_")) {
        if (const auto a = parse_shape_action(action); a && a->ctl && a->handle == Handle::none) {
            if (const auto p = sound_param_of(*a->ctl)) {
                // Issue #423: WORDS and DIRECTION are targets on a SPEECH sound only.
                const auto& shape = model.shape();
                const bool speech = shape.has_zone && shape.track == selected &&
                                    (engine::speech_of(shape.zone, engine::SoundSlot::a) != nullptr ||
                                     engine::speech_of(shape.zone, engine::SoundSlot::b) != nullptr);
                if (speech || (*p != SoundParam::speech_words && *p != SoundParam::speech_direction)) {
                    target = engine::sound_address(selected, *p);
                }
            }
        }
    } else if (action.starts_with("trackfx_")) {
        if (const auto a = parse_track_fx_action(action)) {
            target = track_fx_target(model, *a, a->track.value_or(selected));
        }
    } else if (action.starts_with("midifx_")) {
        if (const auto a = parse_midi_fx_action(action)) {
            target = midi_fx_target(model, *a, a->track.value_or(selected));
        }
    } else if (action.starts_with("master_")) {
        if (const auto a = parse_master_action(action); a && a->kind == MasterAction::Kind::ctl) {
            target = master_target(a->ctl);
        }
    } else if (action.starts_with("mod_")) {
        if (const auto a = parse_mod_action(action)) {
            target = modulator_target(model, *a);
        }
    }
    if (target && mod_target_per_track(*target) && target->track >= model.mod_track_count()) {
        return std::nullopt; // past the engine's tracks
    }
    return target;
}

bool assign_excluded(const ModAddress& target, std::size_t modulator) noexcept
{
    return target.domain == engine::ModDomain::modulator && target.slot == modulator;
}

std::optional<ModAddress> assign_target(const ViewModel& model, std::string_view action, std::size_t modulator)
{
    auto t = mod_target_of(model, action);
    if (t && assign_excluded(*t, modulator)) {
        return std::nullopt;
    }
    return t;
}

std::optional<engine::ModAssignment> find_assignment(const ViewModel& model, std::size_t modulator,
                                                     const ModAddress& target)
{
    const auto& list = model.modulators().list;
    for (const auto& a : list) {
        if (a.modulator == modulator && !a.follow_selected && a.target == target) {
            return a;
        }
    }
    if (!mod_target_per_track(target) || target.track != model.state().selected) {
        return std::nullopt;
    }
    for (const auto& a : list) {
        if (a.modulator == modulator && a.follow_selected && a.target.domain == target.domain &&
            a.target.slot == target.slot && a.target.param == target.param) {
            return a;
        }
    }
    return std::nullopt;
}

std::string assign_banner_text(std::size_t modulator, engine::ModType type, bool one_shot, bool holding)
{
    std::string s = "ASSIGN M" + two_digits(modulator + 1) + " " + std::string(mod_type_name(type));
    if (holding) {
        return s + " \xc2\xb7 TURN A KNOB FOR RANGE";
    }
    if (one_shot) {
        s += " ONCE";
    }
    return s + " \xc2\xb7 TAP A CONTROL \xc2\xb7 DRAG FOR RANGE";
}

// ---------------------------------------------------------------------------
// The range's scale (ADR 0188)

int max_span_percent(const engine::ModRange& shape) noexcept
{
    const float s = shape.to - shape.from;
    if (s == 0.0f || !(s == s)) {
        return 0;
    }
    const float reach = std::max(std::abs(shape.from / s), std::abs(shape.to / s)); // the larger end per unit of span
    return reach > 0.0f ? static_cast<int>(std::floor(100.0f / reach + 1e-3f)) : 0;
}

engine::ModRange scale_mod_range(const engine::ModRange& shape, float span, const engine::ModRange& fallback) noexcept
{
    const engine::ModRange& base = shape.to != shape.from ? shape : fallback;
    const float s = base.to - base.from;
    if (s == 0.0f || !(span == span)) {
        return {};
    }
    const float limit = static_cast<float>(max_span_percent(base)) / 100.0f;
    const float k = std::clamp(span, -limit, limit) / s;
    return {std::clamp(base.from * k, -1.0f, 1.0f), std::clamp(base.to * k, -1.0f, 1.0f)};
}

// ---------------------------------------------------------------------------
// The mode

namespace {

bool assignable(const ViewModel& model, std::size_t modulator) noexcept
{
    return modulator < engine::modulator_count && model.modulators().settings[modulator].type != engine::ModType::none;
}

} // namespace

void AssignMode::start(std::size_t modulator) noexcept
{
    end();
    active_ = true;
    modulator_ = modulator;
}

bool AssignMode::latch(const ViewModel& model, std::size_t modulator)
{
    if (!assignable(model, modulator)) {
        return false;
    }
    if (active_ && modulator_ == modulator) {
        end();
        return true;
    }
    start(modulator);
    return true;
}

bool AssignMode::latch_one_shot(const ViewModel& model, std::size_t modulator)
{
    if (!assignable(model, modulator)) {
        return false;
    }
    if (!active_ || modulator_ != modulator || holding_) {
        start(modulator);
    }
    one_shot_ = true;
    return true;
}

void AssignMode::end() noexcept
{
    cancel();
    active_ = false;
    one_shot_ = false;
    holding_ = false;
    turned_ = false;
}

void AssignMode::validate(const ViewModel& model) noexcept
{
    if (active_ && model.modulators().settings[modulator_].type == engine::ModType::none) {
        end();
    }
}

bool AssignMode::pad_down(const ViewModel& model, std::size_t modulator, double now_ms)
{
    if (!assignable(model, modulator)) {
        return false;
    }
    if (active_ && modulator_ == modulator && !holding_) {
        end(); // ASN again (0162)
        return false;
    }
    start(modulator);
    holding_ = true;
    pad_ms_ = now_ms;
    return true;
}

bool AssignMode::pad_up(std::size_t modulator, double now_ms)
{
    if (!holding() || modulator != modulator_) {
        return false;
    }
    holding_ = false;
    cancel();
    if (turned_ || now_ms - pad_ms_ >= assign::hold_ms) {
        end();
        return true;
    }
    return false; // a tap: latched (0162)
}

AssignResult AssignMode::turn(ViewModel& model, std::string_view knob, const ModAddress& target, float delta)
{
    if (!holding()) {
        return AssignResult::none;
    }
    if (assign_excluded(target, modulator_)) {
        return AssignResult::refused;
    }
    if (!down_ || knob_ != knob || !(turn_target_ == target)) {
        if (!press(model, target)) {
            return AssignResult::none;
        }
        knob_ = std::string(knob);
        turn_target_ = target;
        turn_sum_ = 0.0f;
    }
    dragged_ = true;
    turned_ = true;
    turn_sum_ += delta;
    return set_span(model, start_span_ + std::round(turn_sum_ * assign::steps_per_unit));
}

bool AssignMode::press(const ViewModel& model, const ModAddress& target)
{
    cancel();
    if (!active_ || assign_excluded(target, modulator_)) {
        return false;
    }
    down_ = true;
    target_ = target;
    fallback_ = engine::default_mod_range(model.modulators().settings, modulator_); // a BI MACRO's symmetric (#441)
    const auto found = find_assignment(model, modulator_, target);
    exists_ = found.has_value();
    follow_selected_ = found && found->follow_selected;
    if (found) {
        target_ = found->target; // a SEL one keeps its own address
        range_ = mod_range_of(*found);
        shape_ = range_.to != range_.from ? range_ : fallback_; // FROM = TO: the default's shape
        start_span_ = std::round((range_.to - range_.from) * 100.0f);
    } else {
        range_ = {};
        shape_ = fallback_;
        start_span_ = 0.0f;
    }
    span_ = start_span_;
    return true;
}

AssignResult AssignMode::write(ViewModel& model, const engine::ModRange& range)
{
    if (range.from == 0.0f && range.to == 0.0f) {
        if (!exists_) {
            return AssignResult::none;
        }
        if (!model.remove_modulation(modulator_, target_, follow_selected_)) {
            return AssignResult::refused;
        }
        exists_ = false;
        return AssignResult::removed;
    }
    engine::ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(modulator_);
    a.target = target_;
    set_mod_range(a, range);
    a.follow_selected = follow_selected_;
    if (!model.assign_modulation(a)) {
        return !exists_ && model.modulators().assignments >= engine::mod_assignment_capacity ? AssignResult::full
                                                                                               : AssignResult::refused;
    }
    const bool was = exists_;
    exists_ = true;
    return was ? AssignResult::changed : AssignResult::assigned;
}

AssignResult AssignMode::set_span(ViewModel& model, float percent)
{
    const float limit = static_cast<float>(max_span_percent(shape_));
    const float p = std::clamp(std::round(percent), -limit, limit);
    if (p == span_ && (exists_ || p == 0.0f)) {
        return AssignResult::none;
    }
    const auto range = p == 0.0f ? engine::ModRange{} : scale_mod_range(shape_, p / 100.0f, fallback_);
    const auto r = write(model, range);
    if (r != AssignResult::full && r != AssignResult::refused) {
        span_ = p;
        range_ = range;
    }
    return r;
}

AssignResult AssignMode::drag(ViewModel& model, int dy)
{
    if (!down_ || !active_) {
        return AssignResult::none;
    }
    if (!dragged_ && std::abs(dy) < assign::slop) {
        return AssignResult::none;
    }
    dragged_ = true;
    return set_span(model, start_span_ - static_cast<float>(dy) / assign::px_per_percent);
}

AssignResult AssignMode::release(ViewModel& model)
{
    if (!down_) {
        return AssignResult::none;
    }
    AssignResult r = AssignResult::none;
    if (!dragged_ && !exists_ && active_) {
        r = write(model, fallback_);
        if (r == AssignResult::assigned) {
            range_ = fallback_;
            span_ = std::round((fallback_.to - fallback_.from) * 100.0f);
        }
    }
    down_ = false;
    dragged_ = false;
    if (one_shot_ && active_) {
        end(); // one-shot (issue #127): the first target gesture ends it
    }
    return r;
}

void AssignMode::cancel() noexcept
{
    down_ = false;
    dragged_ = false;
    exists_ = false;
    follow_selected_ = false;
    shape_ = {};
    fallback_ = {};
    start_span_ = 0.0f;
    span_ = 0.0f;
    range_ = {};
    knob_.clear();
    turn_sum_ = 0.0f;
}

} // namespace pun::ui
