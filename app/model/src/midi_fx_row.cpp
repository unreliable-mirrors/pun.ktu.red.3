// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/midi_fx_row.hpp>

#include <pun/engine/midi_fx_print.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/rate_source.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>

namespace pun::ui {

namespace {

using engine::ArpMidiEffect;
using engine::ChorderMidiEffect;
using engine::GlideMidiEffect;
using engine::MidiFxParams;
using engine::MidiFxType;
using engine::OffsetMidiEffect;

constexpr std::string_view dot = " \xc2\xb7 "; // " · "

int iparam(const MidiFxParams& p, std::size_t i, int lo, int hi) noexcept
{
    const float v = p.values[i];
    if (v != v) {
        return lo;
    }
    return std::clamp(static_cast<int>(std::lround(v)), lo, hi);
}

std::string signed_int(int v)
{
    return v > 0 ? "+" + std::to_string(v) : std::to_string(v);
}

void sort_unique(std::vector<std::uint8_t>& v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

bool capture_armed(const MidiFxParams& p) noexcept
{
    return p.values[ChorderMidiEffect::capture] >= 0.5f;
}

std::uint32_t custom_mask(const MidiFxParams& p) noexcept
{
    const float v = p.values[ChorderMidiEffect::custom];
    return v == v && v >= 0.0f ? static_cast<std::uint32_t>(v) : ChorderMidiEffect::major_mask;
}

// The chord's intervals for the slot's parameters.
std::vector<int> chord_intervals(const MidiFxParams& p)
{
    std::array<int, ChorderMidiEffect::max_notes> out{};
    const auto n = ChorderMidiEffect::intervals(
        iparam(p, ChorderMidiEffect::shape, 0, ChorderMidiEffect::shape_count - 1), custom_mask(p),
        iparam(p, ChorderMidiEffect::inversion, 0, ChorderMidiEffect::max_inversion),
        iparam(p, ChorderMidiEffect::voicing, 0, ChorderMidiEffect::voicing_count - 1), out);
    return {out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n)};
}

int offset_shift(const MidiFxParams& p) noexcept
{
    return OffsetMidiEffect::shift_of(p.values[OffsetMidiEffect::offset],
                                      iparam(p, OffsetMidiEffect::mode, 0, 1));
}

// ---------------------------------------------------------------------------
// The controls

// The source (issue #306) takes the Rate's place on MOD. Velocity and Rate
// Mode come last: the seven before them keep their panel knobs.
constexpr std::array<MidiFxCtlSpec, 10> arp_controls{{
    {"mode", "Mode", FxCtlKind::choice, 120},
    {"rate", "Rate", FxCtlKind::tile, 72}, // issue #437: a stepped slider, 1 BAR .. 1/32
    {"source", "Rate", FxCtlKind::tile, 72},
    {"feel", "Feel", FxCtlKind::choice, 104},
    {"octaves", "Octaves", FxCtlKind::choice, 88},
    {"gate", "Gate", FxCtlKind::tile, 72},
    {"swing", "Swing", FxCtlKind::tile, 72},
    {"latch", "Latch", FxCtlKind::choice, 72},
    {"velocity", "Velocity", FxCtlKind::tile, 72},
    {"ratemode", "Rate Mode", FxCtlKind::choice, 80},
}};
enum ArpCtl : std::size_t {
    a_mode, a_rate, a_source, a_feel, a_octaves, a_gate, a_swing, a_latch, a_velocity, a_ratemode
};
static_assert(ArpMidiEffect::source_count == static_cast<int>(engine::modulator_count));

std::size_t arp_source(const MidiFxParams& p) noexcept
{
    return static_cast<std::size_t>(iparam(p, ArpMidiEffect::source, 0, ArpMidiEffect::source_count - 1));
}

// Issue #437 (ADR 0459): the Rate's step, -2 (1 BAR) .. 3 (1/32); the slider's value.
int arp_division(const MidiFxParams& p) noexcept
{
    return iparam(p, ArpMidiEffect::division, ArpMidiEffect::min_division, ArpMidiEffect::max_division);
}

// The ARP's Rate and its source share a place: the one not shown.
bool control_hidden(MidiFxType type, std::size_t ctl, bool rate_mod) noexcept
{
    return type == MidiFxType::arp && ctl == (rate_mod ? a_rate : a_source);
}

constexpr std::array<MidiFxCtlSpec, 8> chord_controls{{
    {"shape", "Shape", FxCtlKind::choice, 96},
    {"capture", "Capture", FxCtlKind::tap, 136},
    {"inversion", "Inversion", FxCtlKind::choice, 96},
    {"voicing", "Voicing", FxCtlKind::choice, 96},
    {"strum", "Strum", FxCtlKind::tile, 72},
    {"sync", "Sync", FxCtlKind::choice, 72},
    {"direction", "Direction", FxCtlKind::choice, 88},
    {"tilt", "Vel Tilt", FxCtlKind::tile, 80},
}};
enum ChordCtl : std::size_t { c_shape, c_capture, c_inversion, c_voicing, c_strum, c_sync, c_direction, c_tilt };

// SLIDE (ADR 0358): beside Offset, how long held notes take to follow it.
constexpr std::array<MidiFxCtlSpec, 6> offset_controls{{
    {"offset", "Offset", FxCtlKind::tile, 88},
    {"slide", "Slide", FxCtlKind::tile, 88},
    {"units", "Mode", FxCtlKind::choice, 120},
    {"nudge_down", "Nudge", FxCtlKind::tap, 56},
    {"nudge_up", "", FxCtlKind::tap, 56},
    {"nudge_zero", "", FxCtlKind::tap, 56},
}};
enum OffsetCtl : std::size_t { o_offset, o_slide, o_units, o_down, o_up, o_zero };

// GLIDE (ADR 0205): the keys say GLIDE, as CHORD has a Sync of its own.
constexpr std::array<MidiFxCtlSpec, 3> glide_controls{{
    {"glide_time", "Time", FxCtlKind::tile, 88},
    {"glide_sync", "Sync", FxCtlKind::choice, 88},
    {"glide_hold", "Hold", FxCtlKind::choice, 72},
}};
enum GlideCtl : std::size_t { g_time, g_sync, g_hold };

constexpr std::array<std::string_view, 10> value_keys{"gate", "swing",  "velocity",   "source", "strum",
                                                     "tilt", "offset", "glide_time", "slide", "rate"};

// OFFSET's SLIDE: "80 MS".
std::string offset_slide_text(const MidiFxParams& p)
{
    return std::to_string(iparam(p, OffsetMidiEffect::slide, 0, static_cast<int>(OffsetMidiEffect::max_slide_ms))) +
           " MS";
}

int glide_sync(const MidiFxParams& p) noexcept
{
    return iparam(p, GlideMidiEffect::sync, 0, GlideMidiEffect::sync_count - 1);
}

bool glide_hold(const MidiFxParams& p) noexcept
{
    return p.values[GlideMidiEffect::hold] >= 0.5f;
}

// "80 MS", or the note value while synced.
std::string glide_time_text(const MidiFxParams& p)
{
    const int sync = glide_sync(p);
    if (sync > 0) {
        return GlideMidiEffect::sync_name(sync);
    }
    return std::to_string(iparam(p, GlideMidiEffect::time, 0, static_cast<int>(GlideMidiEffect::max_time_ms))) + " MS";
}

ValueSpec spec(float min, float max, float def, const char* unit, bool centred = false)
{
    ValueSpec s;
    s.min = min;
    s.max = max;
    s.def = def;
    s.decimals = 0;
    s.unit = unit;
    s.centred = centred;
    return s;
}

} // namespace

std::string midi_fx_name(MidiFxType type)
{
    return engine::midi_fx_type_name(type);
}

std::size_t midi_fx_count(const engine::MidiFxChainStatus& chain) noexcept
{
    std::size_t n = 0;
    while (n < midi_fx_slots && chain.slots[n].type != MidiFxType::none) {
        ++n;
    }
    return n;
}

// ---------------------------------------------------------------------------
// What goes through

MidiFxFlow midi_fx_flow(const engine::MidiFxChainStatus& chain, const std::array<MidiFxStepView, midi_fx_slots>& steps,
                        std::vector<std::uint8_t> held)
{
    MidiFxFlow flow;
    sort_unique(held);
    auto cur = std::move(held);
    for (std::size_t i = 0; i < midi_fx_slots; ++i) {
        const auto& s = chain.slots[i];
        if (s.type == MidiFxType::none) {
            continue;
        }
        flow.in[i] = cur;
        std::vector<std::uint8_t> out;
        if (chain.bypass || !s.on) {
            out = cur;
        } else {
            switch (s.type) {
            case MidiFxType::offset: {
                const int shift = offset_shift(s.params);
                for (const auto n : cur) {
                    const int p = n + shift;
                    if (p >= 0 && p <= 127) {
                        out.push_back(static_cast<std::uint8_t>(p));
                    }
                }
                break;
            }
            case MidiFxType::chord: {
                if (capture_armed(s.params)) {
                    out = cur; // the chord to capture passes as played
                    break;
                }
                const auto iv = chord_intervals(s.params);
                for (const auto n : cur) {
                    for (const int k : iv) {
                        const int p = n + k;
                        if (p >= 0 && p <= 127) {
                            out.push_back(static_cast<std::uint8_t>(p));
                        }
                    }
                }
                break;
            }
            case MidiFxType::arp:
                if (steps[i].playing) {
                    out.push_back(steps[i].pitch);
                }
                break;
            case MidiFxType::pass_through: {
                const int t = static_cast<int>(std::lround(s.params.values[engine::PassThroughMidiEffect::transpose]));
                for (const auto n : cur) {
                    const int p = n + t;
                    if (p >= 0 && p <= 127) {
                        out.push_back(static_cast<std::uint8_t>(p));
                    }
                }
                break;
            }
            case MidiFxType::glide:
                // Mono: one note sounds. Keys held when the chain changes
                // come out in pitch order (ADR 0210), so the highest.
                if (!cur.empty()) {
                    out.push_back(cur.back());
                }
                break;
            case MidiFxType::none: break;
            }
        }
        sort_unique(out);
        flow.out[i] = out;
        cur = std::move(out);
    }
    return flow;
}

std::string notes_text(const std::vector<std::uint8_t>& notes, std::size_t max)
{
    if (notes.empty()) {
        return "-";
    }
    std::string s;
    for (std::size_t i = 0; i < notes.size() && i < max; ++i) {
        if (!s.empty()) {
            s += ' ';
        }
        s += note_name(notes[i]);
    }
    if (notes.size() > max) {
        s += " +" + std::to_string(notes.size() - max);
    }
    return s;
}

// ---------------------------------------------------------------------------
// The row

bool midi_fx_rate_mod(MidiFxType type, const MidiFxParams& p) noexcept
{
    return type == MidiFxType::arp &&
           iparam(p, ArpMidiEffect::rate_mode, ArpMidiEffect::rate_sync, ArpMidiEffect::rate_mod) ==
               ArpMidiEffect::rate_mod;
}

bool midi_fx_resting(const engine::MidiFxSlotStatus& slot, std::span<const engine::ModulatorSettings> modulators) noexcept
{
    if (!midi_fx_rate_mod(slot.type, slot.params)) {
        return false;
    }
    const auto source = arp_source(slot.params);
    return source < modulators.size() && (modulators[source].type == engine::ModType::none || !modulators[source].on);
}

std::string midi_fx_settings(MidiFxType type, const MidiFxParams& p,
                             std::span<const engine::ModulatorSettings> modulators)
{
    std::string s;
    switch (type) {
    case MidiFxType::arp: {
        const int octaves = iparam(p, ArpMidiEffect::octaves, 1, ArpMidiEffect::max_octaves);
        s += ArpMidiEffect::mode_name(iparam(p, ArpMidiEffect::mode, 0, ArpMidiEffect::mode_count - 1));
        s += dot;
        if (midi_fx_rate_mod(type, p)) {
            s += rate_source_text(arp_source(p), modulators); // issue #306
        } else {
            s += ArpMidiEffect::division_name(arp_division(p),
                                              iparam(p, ArpMidiEffect::feel, 0, ArpMidiEffect::feel_count - 1));
        }
        s += dot;
        s += std::to_string(octaves) + " OCT";
        break;
    }
    case MidiFxType::chord: {
        s += ChorderMidiEffect::shape_name(iparam(p, ChorderMidiEffect::shape, 0, ChorderMidiEffect::shape_count - 1));
        const int inv = iparam(p, ChorderMidiEffect::inversion, 0, ChorderMidiEffect::max_inversion);
        s += dot;
        s += inv == 0 ? std::string("ROOT") : "INV " + std::to_string(inv);
        s += dot;
        s += ChorderMidiEffect::voicing_name(
            iparam(p, ChorderMidiEffect::voicing, 0, ChorderMidiEffect::voicing_count - 1));
        const int sync = iparam(p, ChorderMidiEffect::strum_sync, 0, ChorderMidiEffect::sync_count - 1);
        const int ms = iparam(p, ChorderMidiEffect::strum, 0, static_cast<int>(ChorderMidiEffect::max_strum_ms));
        if (sync > 0) {
            s += dot;
            s += ChorderMidiEffect::sync_name(sync);
        } else if (ms > 0) {
            s += dot;
            s += std::to_string(ms) + " MS";
        }
        break;
    }
    case MidiFxType::offset: {
        const int shift = offset_shift(p);
        if (iparam(p, OffsetMidiEffect::mode, 0, 1) == OffsetMidiEffect::octaves) {
            s = signed_int(shift / 12) + " OCT";
        } else {
            s = signed_int(shift) + " ST";
        }
        s += dot;
        s += offset_slide_text(p); // ADR 0358
        break;
    }
    case MidiFxType::glide:
        s = glide_time_text(p);
        if (glide_hold(p)) {
            s += dot;
            s += "HOLD";
        }
        break;
    case MidiFxType::pass_through:
        s = signed_int(static_cast<int>(std::lround(p.values[engine::PassThroughMidiEffect::transpose]))) + " ST";
        break;
    case MidiFxType::none: break;
    }
    return s;
}

std::string midi_fx_glide_hint(const engine::MidiFxChainStatus& chain, std::size_t slot)
{
    if (slot >= midi_fx_slots || chain.slots[slot].type != MidiFxType::glide) {
        return {};
    }
    for (std::size_t i = slot + 1; i < midi_fx_slots; ++i) {
        const auto& s = chain.slots[i];
        if (s.on && (s.type == MidiFxType::arp || s.type == MidiFxType::chord)) {
            return midi_fx_name(s.type) + " AFTER: NO GLIDE";
        }
    }
    return {};
}

MidiFxTileLook midi_fx_tile_look(const engine::MidiFxSlotStatus& slot, const MidiFxStepView& steps,
                                 const std::vector<std::uint8_t>& in, const std::vector<std::uint8_t>& out, bool open,
                                 bool bypass, std::string_view hint,
                                 std::span<const engine::ModulatorSettings> modulators)
{
    MidiFxTileLook t;
    t.name = midi_fx_name(slot.type);
    t.settings = midi_fx_settings(slot.type, slot.params, modulators);
    t.on = slot.on;
    t.open = open;
    t.bypassed = bypass;
    if (slot.type == MidiFxType::arp) {
        t.latch = slot.params.values[ArpMidiEffect::latch] >= 0.5f;
        t.tag = "LATCH";
    }
    if (slot.type == MidiFxType::glide) {
        t.latch = glide_hold(slot.params);
        t.tag = "HOLD";
    }
    if (slot.type == MidiFxType::chord) {
        t.armed = capture_armed(slot.params);
    }
    if (bypass) {
        t.now = "BYPASSED";
        return t;
    }
    if (!slot.on) {
        t.now = "OFF";
        return t;
    }
    switch (slot.type) {
    case MidiFxType::arp:
        if (midi_fx_resting(slot, modulators)) {
            t.now = "RESTING"; // issue #306; the settings say why ("M3 OFF")
        } else if (steps.playing && steps.steps > 0) {
            t.steps = steps.steps;
            t.step = steps.step;
            t.now = "STEP " + std::to_string(steps.step + 1) + "/" + std::to_string(steps.steps) + " " +
                    note_name(steps.pitch);
        } else {
            t.now = in.empty() ? "NO NOTES" : "WAITING";
        }
        break;
    case MidiFxType::chord:
        if (t.armed) {
            t.now = "PLAY A CHORD";
            break;
        }
        [[fallthrough]];
    default:
        t.now = in.empty() ? "NO NOTES" : notes_text(in, 2) + " > " + notes_text(out, 3);
        break;
    }
    if (!hint.empty()) {
        t.now = std::string(hint); // GLIDE's: more use than what goes through
    }
    return t;
}

bool midi_fx_print_shown(const engine::MidiFxChainStatus& chain, bool clip) noexcept
{
    return clip && engine::midi_fx_print_slots(chain) != 0;
}

MidiFxRowLayout layout_midi_fx_row(int width, std::size_t count, bool print) noexcept
{
    using namespace midi_fx_row;
    MidiFxRowLayout l;
    const int y = pad;
    const int h = frame::midi_fx_row_height - 2 * pad;
    l.chain = Rect{0, y, chain_w, h};
    const int x0 = chain_w + gap;
    // Issue #446: with 4 effects PRINT takes + ADD's column, wider.
    const int reserve = print && count >= midi_fx_slots ? print_w : add_w;
    const int col = std::max(on_w + min_target_px, (width - x0 - reserve - 4 * gap) / 4);
    count = std::min(count, midi_fx_slots);
    for (std::size_t i = 0; i < count; ++i) {
        const int x = x0 + static_cast<int>(i) * (col + gap);
        l.tiles[i] = Rect{x, y, col, h};
        l.on[i] = Rect{x, y + (h - on_w) / 2, on_w, on_w};
        l.body[i] = Rect{x + on_w, y, col - on_w, h};
    }
    if (count < midi_fx_slots) {
        l.add = Rect{x0 + static_cast<int>(count) * (col + gap), y, add_w, h};
    }
    if (print) { // issue #446: after + ADD, or in its place with 4 effects
        const int x = l.add.empty() ? x0 + static_cast<int>(count) * (col + gap) : l.add.right() + gap;
        if (x + print_w <= width) {
            l.print = Rect{x, y, print_w, h};
        }
    }
    return l;
}

MidiFxNoteLayout layout_midi_fx_note(const MidiFxRowLayout& row, int width, std::optional<std::size_t> anchor,
                                     int text_w, bool undo) noexcept
{
    using namespace midi_fx_row;
    MidiFxNoteLayout l;
    const int lo = row.chain.right() + 8;
    const int right_max = width - 4;
    const int y = (frame::midi_fx_row_height - note_h) / 2;
    Rect at;
    if (anchor && *anchor < midi_fx_slots) {
        at = !row.tiles[*anchor].empty() ? row.tiles[*anchor] : row.add;
    }
    int left = right_max; // no anchor: at the right end
    int room = right_max - lo;
    if (!at.empty()) {
        // Beside the tile, on the side with more room, never over it.
        const int after = right_max - (at.right() + 4);
        const int before = at.x - 4 - lo;
        room = std::max(after, before);
        left = after >= before ? at.right() + 4 : -1;
    }
    const int undo_room = undo ? undo_w + 4 : 0;
    int note_w = std::max(0, std::min(text_w, room - undo_room));
    if (note_w < note_min_w) {
        note_w = 0;
    }
    const int w = note_w + (undo ? (note_w > 0 ? 4 : 0) + undo_w : 0);
    if (w == 0) {
        return l;
    }
    if (left < 0) {
        left = at.x - 4 - w; // before the tile
    } else if (at.empty()) {
        left = right_max - w;
    }
    left = std::clamp(left, lo, std::max(lo, right_max - w));
    if (note_w > 0) {
        l.note = Rect{left, y, note_w, note_h};
    }
    if (undo) {
        l.undo = Rect{left + w - undo_w, y, undo_w, note_h};
    }
    return l;
}

MidiFxAddLayout layout_midi_fx_add(int width, bool paste) noexcept
{
    using namespace midi_fx_row;
    MidiFxAddLayout l;
    const int y = pad;
    const int h = frame::midi_fx_row_height - 2 * pad;
    l.title = Rect{0, y, 220, h};
    int x = 220 + gap;
    int w = 120;
    if (paste) {
        // Issue #234: PASTE first, one and a half types wide; the types
        // narrow so that CANCEL still fits (109 px at 960).
        const int n = static_cast<int>(l.types.size());
        const int span = width - x - chain_w - (n + 1) * gap;
        w = std::clamp((2 * span) / (2 * n + 3), min_target_px, 120);
        l.paste = Rect{x, y, w + w / 2, h};
        x = l.paste.right() + gap;
    }
    for (auto& r : l.types) {
        r = Rect{x, y, w, h};
        x += w + gap;
    }
    l.cancel = Rect{std::max(x, width - chain_w), y, chain_w, h};
    return l;
}

// ---------------------------------------------------------------------------
// The row's modes

void MidiFxRowUi::tap_add(std::size_t count) noexcept
{
    if (count < midi_fx_slots) {
        mode_ = Mode::add;
        touched_ = count; // issue #234: the empty slot at the end (a PASTE there fills it)
    }
}

void MidiFxRowUi::tap_body(std::size_t slot) noexcept
{
    touched_ = slot;
    if (open_ && *open_ == slot) {
        open_.reset();
    } else {
        open_ = slot;
    }
}

void MidiFxRowUi::long_press(std::size_t slot) noexcept
{
    mode_ = Mode::edit;
    strip_ = slot;
    touched_ = slot;
}

void MidiFxRowUi::replace() noexcept
{
    if (mode_ == Mode::edit) {
        mode_ = Mode::replace;
    }
}

void MidiFxRowUi::back() noexcept
{
    mode_ = mode_ == Mode::replace ? Mode::edit : Mode::row;
}

void MidiFxRowUi::added(std::size_t slot) noexcept
{
    mode_ = Mode::row;
    open_ = slot;
    touched_ = slot;
    end_note(); // issue #234: one step
}

void MidiFxRowUi::replaced(std::size_t slot) noexcept
{
    mode_ = Mode::row;
    open_ = slot;
    touched_ = slot;
    end_note();
}

void MidiFxRowUi::removed(std::size_t slot) noexcept
{
    mode_ = Mode::row;
    if (open_) {
        if (*open_ == slot) {
            open_.reset();
        } else if (*open_ > slot) {
            --*open_;
        }
    }
    if (touched_) {
        if (*touched_ == slot) {
            touched_.reset();
        } else if (*touched_ > slot) {
            --*touched_;
        }
    }
    end_note();
}

void MidiFxRowUi::moved(std::size_t slot, int direction) noexcept
{
    const auto to = static_cast<std::size_t>(static_cast<int>(slot) + direction);
    if (strip_ == slot) {
        strip_ = to;
    }
    if (open_) {
        if (*open_ == slot) {
            open_ = to;
        } else if (*open_ == to) {
            open_ = slot;
        }
    }
    if (touched_) {
        if (*touched_ == slot) {
            touched_ = to;
        } else if (*touched_ == to) {
            touched_ = slot;
        }
    }
    end_note();
}

void MidiFxRowUi::duplicated(std::size_t slot) noexcept
{
    if (open_ && *open_ > slot) {
        ++*open_;
    }
    if (touched_ && *touched_ > slot) {
        ++*touched_;
    }
    end_note();
}

void MidiFxRowUi::validate(std::size_t count) noexcept
{
    if (open_ && *open_ >= count) {
        open_.reset();
    }
    if ((mode_ == Mode::edit || mode_ == Mode::replace) && strip_ >= count) {
        mode_ = Mode::row;
    }
    if (mode_ == Mode::add && count >= midi_fx_slots) {
        mode_ = Mode::row;
    }
    // Issue #234: an effect, or the empty slot right after the last one.
    if (touched_ && (*touched_ > count || *touched_ >= midi_fx_slots)) {
        touched_.reset();
    }
}

// ---------------------------------------------------------------------------
// COPY / PASTE (issue #234; ADR 0270, 0273)

void MidiFxRowUi::touched(std::size_t slot) noexcept
{
    if (slot < midi_fx_slots) {
        touched_ = slot;
    }
}

void MidiFxRowUi::end_note() noexcept
{
    note_.clear();
    note_slot_.reset();
    paste_.reset();
}

void MidiFxRowUi::copied(std::size_t slot, std::string note, double now_ms)
{
    touched(slot);
    note_ = std::move(note);
    note_slot_ = slot;
    note_until_ = now_ms + midi_fx_row::copy_note_ms;
    paste_.reset(); // the box says one thing
}

void MidiFxRowUi::pasted(std::size_t slot, engine::MidiFxType type, std::size_t track, std::string note,
                         double now_ms)
{
    if (slot >= midi_fx_slots) {
        return;
    }
    mode_ = Mode::row;
    touched_ = slot;
    flash_ = slot;
    flash_until_ = now_ms + midi_fx_row::flash_ms;
    note_ = std::move(note);
    note_slot_ = slot;
    note_until_ = now_ms + midi_fx_row::undo_ms;
    paste_ = UndoPaste{track, slot, type};
}

std::optional<MidiFxRowUi::UndoPaste> MidiFxRowUi::undo_paste(const engine::MidiFxChainStatus& chain,
                                                              std::size_t track, double now_ms) const noexcept
{
    if (!paste_ || paste_->track != track || now_ms >= note_until_ || paste_->slot >= midi_fx_slots ||
        chain.slots[paste_->slot].type != paste_->type) {
        return std::nullopt;
    }
    return paste_;
}

void MidiFxRowUi::unpasted(std::size_t slot, std::string note, double now_ms)
{
    if (slot < midi_fx_slots) {
        touched_ = slot;
        flash_ = slot;
        flash_until_ = now_ms + midi_fx_row::flash_ms;
    }
    note_ = std::move(note);
    note_slot_ = slot;
    note_until_ = now_ms + midi_fx_row::undone_note_ms;
    paste_.reset();
}

void MidiFxRowUi::validate_paste(const engine::MidiFxChainStatus& chain) noexcept
{
    if (paste_ && (paste_->slot >= midi_fx_slots || chain.slots[paste_->slot].type != paste_->type)) {
        paste_.reset(); // the pasted effect went: nothing to take back
    }
}

bool MidiFxRowUi::expire(double now_ms, bool hold) noexcept
{
    bool changed = false;
    if (hold && !note_.empty()) {
        // Learning: the note and UNDO wait (their time starts again after).
        note_until_ = std::max(note_until_, now_ms + midi_fx_row::undo_ms);
    }
    if (flash_ && now_ms >= flash_until_) {
        flash_.reset();
        changed = true;
    }
    if (!note_.empty() && now_ms >= note_until_) {
        end_note();
        changed = true;
    }
    return changed;
}

void MidiFxRowUi::forget() noexcept
{
    touched_.reset();
    flash_.reset();
    end_note();
}

MidiFxEditAvailable midi_fx_edit_available(std::size_t slot, std::size_t count, MidiFxType clip)
{
    MidiFxEditAvailable a;
    if (slot == 0) {
        a.reason[static_cast<std::size_t>(MidiFxEdit::move_left)] = "FIRST";
    }
    if (slot + 1 >= count) {
        a.reason[static_cast<std::size_t>(MidiFxEdit::move_right)] = "LAST";
    }
    if (count >= midi_fx_slots) {
        a.reason[static_cast<std::size_t>(MidiFxEdit::duplicate)] = "4 OF 4";
    }
    if (clip == MidiFxType::none) {
        a.reason[static_cast<std::size_t>(MidiFxEdit::paste)] = "NOTHING COPIED"; // issue #234
    }
    return a;
}

std::string midi_fx_edit_name(MidiFxEdit edit, MidiFxType clip)
{
    switch (edit) {
    case MidiFxEdit::move_left: return "\xe2\x97\x80 MOVE";
    case MidiFxEdit::move_right: return "MOVE \xe2\x96\xb6";
    case MidiFxEdit::duplicate: return "DUPLICATE";
    case MidiFxEdit::replace: return "REPLACE";
    case MidiFxEdit::copy: return "COPY"; // issue #234
    case MidiFxEdit::paste: return clip == MidiFxType::none ? std::string("PASTE") : "PASTE " + midi_fx_name(clip);
    case MidiFxEdit::count: break;
    }
    return {};
}

engine::MidiFxSlotStatus midi_fx_defaults(MidiFxType type)
{
    // Issue #234: a chain of its own makes the effect as the engine would.
    engine::MidiFxChain chain;
    if (!engine::valid_midi_fx_type(type) || !chain.set(0, type)) {
        return {};
    }
    auto s = chain.status().slots[0];
    (void)chain.collect();
    return s;
}

// ---------------------------------------------------------------------------
// The detail's controls

std::span<const MidiFxCtlSpec> midi_fx_controls(MidiFxType type) noexcept
{
    switch (type) {
    case MidiFxType::arp: return arp_controls;
    case MidiFxType::chord: return chord_controls;
    case MidiFxType::offset: return offset_controls;
    case MidiFxType::glide: return glide_controls;
    default: return {};
    }
}

std::optional<std::size_t> midi_fx_control_index(MidiFxType type, std::string_view key) noexcept
{
    const auto c = midi_fx_controls(type);
    for (std::size_t i = 0; i < c.size(); ++i) {
        if (c[i].key == key) {
            return i;
        }
    }
    return std::nullopt;
}

std::vector<std::string> midi_fx_ctl_choices(MidiFxType type, std::size_t ctl)
{
    std::vector<std::string> out;
    switch (type) {
    case MidiFxType::arp:
        switch (ctl) {
        case a_mode:
            for (int i = 0; i < ArpMidiEffect::mode_count; ++i) {
                out.emplace_back(ArpMidiEffect::mode_name(i));
            }
            break;
        case a_feel: out = {"STRAIGHT", "TRIPLET", "DOTTED"}; break;
        case a_octaves: out = {"1", "2", "3", "4"}; break;
        case a_latch: out = {"OFF", "ON"}; break;
        case a_ratemode:
            out = {ArpMidiEffect::rate_mode_name(ArpMidiEffect::rate_sync),
                   ArpMidiEffect::rate_mode_name(ArpMidiEffect::rate_mod)};
            break;
        default: break;
        }
        break;
    case MidiFxType::chord:
        switch (ctl) {
        case c_shape:
            for (int i = 0; i < ChorderMidiEffect::shape_count; ++i) {
                out.emplace_back(ChorderMidiEffect::shape_name(i));
            }
            break;
        case c_inversion: out = {"ROOT", "INV 1", "INV 2", "INV 3"}; break;
        case c_voicing:
            for (int i = 0; i < ChorderMidiEffect::voicing_count; ++i) {
                out.emplace_back(ChorderMidiEffect::voicing_name(i));
            }
            break;
        case c_sync:
            for (int i = 0; i < ChorderMidiEffect::sync_count; ++i) {
                out.emplace_back(ChorderMidiEffect::sync_name(i));
            }
            break;
        case c_direction:
            for (int i = 0; i < ChorderMidiEffect::direction_count; ++i) {
                out.emplace_back(ChorderMidiEffect::direction_name(i));
            }
            break;
        default: break;
        }
        break;
    case MidiFxType::offset:
        if (ctl == o_units) {
            out = {"SEMITONES", "OCTAVES"};
        }
        break;
    case MidiFxType::glide:
        if (ctl == g_sync) {
            for (int i = 0; i < GlideMidiEffect::sync_count; ++i) {
                out.emplace_back(GlideMidiEffect::sync_name(i));
            }
        } else if (ctl == g_hold) {
            out = {"OFF", "ON"};
        }
        break;
    default: break;
    }
    return out;
}

ValueSpec midi_fx_ctl_value_spec(MidiFxType type, std::size_t ctl)
{
    switch (type) {
    case MidiFxType::arp:
        if (ctl == a_gate) {
            return spec(1.0f, 100.0f, 50.0f, "%");
        }
        if (ctl == a_swing) {
            return spec(50.0f, 75.0f, 50.0f, "%");
        }
        if (ctl == a_velocity) {
            return spec(0.0f, 100.0f, 100.0f, "%");
        }
        if (ctl == a_rate) { // issue #437: the steps, 1 BAR (left) .. 1/32
            return ValueSpec{static_cast<float>(ArpMidiEffect::min_division),
                             static_cast<float>(ArpMidiEffect::max_division),
                             static_cast<float>(ArpMidiEffect::default_division), 0, Curve::linear, ""};
        }
        if (ctl == a_source) {
            return rate_source_spec();
        }
        break;
    case MidiFxType::chord:
        if (ctl == c_strum) {
            return spec(0.0f, ChorderMidiEffect::max_strum_ms, 0.0f, "MS");
        }
        if (ctl == c_tilt) {
            return spec(-100.0f, 100.0f, 0.0f, "%", true);
        }
        break;
    case MidiFxType::offset:
        if (ctl == o_offset) {
            return spec(-24.0f, 24.0f, 0.0f, "ST", true);
        }
        if (ctl == o_slide) {
            // Linear, as GLIDE's Time and its modulation range (ADR 0358).
            return spec(0.0f, OffsetMidiEffect::max_slide_ms, OffsetMidiEffect::default_slide_ms, "MS");
        }
        break;
    case MidiFxType::glide:
        if (ctl == g_time) {
            // Linear, as its modulation range (ADR 0210).
            return spec(0.0f, GlideMidiEffect::max_time_ms, GlideMidiEffect::default_time_ms, "MS");
        }
        break;
    default: break;
    }
    return {};
}

MidiFxCtlState midi_fx_ctl_state(MidiFxType type, std::size_t ctl, const MidiFxParams& p,
                                 std::span<const engine::ModulatorSettings> modulators)
{
    MidiFxCtlState s;
    switch (type) {
    case MidiFxType::arp:
        // Issue #306: what MOD doesn't use.
        s.dim = midi_fx_rate_mod(type, p) && (ctl == a_feel || ctl == a_gate || ctl == a_swing);
        switch (ctl) {
        case a_mode: s.index = iparam(p, ArpMidiEffect::mode, 0, ArpMidiEffect::mode_count - 1); break;
        case a_rate: // issue #437: "1 BAR", "1/16T"
            s.value = static_cast<float>(arp_division(p));
            s.text = ArpMidiEffect::division_name(arp_division(p),
                                                  iparam(p, ArpMidiEffect::feel, 0, ArpMidiEffect::feel_count - 1));
            break;
        case a_feel: s.index = iparam(p, ArpMidiEffect::feel, 0, ArpMidiEffect::feel_count - 1); break;
        case a_octaves: s.index = iparam(p, ArpMidiEffect::octaves, 1, ArpMidiEffect::max_octaves) - 1; break;
        case a_gate: s.value = 100.0f * p.values[ArpMidiEffect::gate]; break;
        case a_swing: s.value = 100.0f * p.values[ArpMidiEffect::swing]; break;
        case a_latch:
            s.index = iparam(p, ArpMidiEffect::latch, 0, 1);
            s.active = s.index == 1;
            break;
        case a_velocity: s.value = 100.0f * p.values[ArpMidiEffect::velocity]; break;
        case a_ratemode: s.index = midi_fx_rate_mod(type, p) ? 1 : 0; break;
        case a_source:
            s.value = static_cast<float>(arp_source(p));
            s.text = rate_source_text(arp_source(p), modulators);
            break;
        default: break;
        }
        break;
    case MidiFxType::chord: {
        const int sync = iparam(p, ChorderMidiEffect::strum_sync, 0, ChorderMidiEffect::sync_count - 1);
        switch (ctl) {
        case c_shape: s.index = iparam(p, ChorderMidiEffect::shape, 0, ChorderMidiEffect::shape_count - 1); break;
        case c_capture:
            s.active = capture_armed(p);
            s.text = s.active ? "PLAY A CHORD" : "CAPTURE";
            break;
        case c_inversion: s.index = iparam(p, ChorderMidiEffect::inversion, 0, 3); break;
        case c_voicing:
            s.index = iparam(p, ChorderMidiEffect::voicing, 0, ChorderMidiEffect::voicing_count - 1);
            break;
        case c_strum:
            s.value = p.values[ChorderMidiEffect::strum];
            s.dim = sync != 0; // synced: the ms are not used
            break;
        case c_sync: s.index = sync; break;
        case c_direction:
            s.index = iparam(p, ChorderMidiEffect::strum_dir, 0, ChorderMidiEffect::direction_count - 1);
            break;
        case c_tilt: s.value = 100.0f * p.values[ChorderMidiEffect::vel_tilt]; break;
        default: break;
        }
        break;
    }
    case MidiFxType::offset: {
        const bool octaves = iparam(p, OffsetMidiEffect::mode, 0, 1) == OffsetMidiEffect::octaves;
        switch (ctl) {
        case o_offset:
            // In OCTAVES the shift that plays (the offset snapped to octaves).
            s.value = octaves ? static_cast<float>(offset_shift(p)) : p.values[OffsetMidiEffect::offset];
            break;
        case o_slide: s.value = p.values[OffsetMidiEffect::slide]; break;
        case o_units: s.index = octaves ? 1 : 0; break;
        case o_down: s.text = octaves ? "-12" : "-1"; break;
        case o_up: s.text = octaves ? "+12" : "+1"; break;
        case o_zero: s.text = "0"; break;
        default: break;
        }
        break;
    }
    case MidiFxType::glide:
        switch (ctl) {
        case g_time:
            s.value = p.values[GlideMidiEffect::time];
            if (glide_sync(p) > 0) {
                s.text = GlideMidiEffect::sync_name(glide_sync(p)); // the note value plays, not the ms
            }
            break;
        case g_sync: s.index = glide_sync(p); break;
        case g_hold:
            s.index = glide_hold(p) ? 1 : 0;
            s.active = s.index == 1;
            break;
        default: break;
        }
        break;
    default: break;
    }
    return s;
}

MidiFxWrites midi_fx_set_choice(MidiFxType type, std::size_t ctl, int index)
{
    const auto f = static_cast<float>(std::max(0, index));
    switch (type) {
    case MidiFxType::arp:
        switch (ctl) {
        case a_mode: return {{ArpMidiEffect::mode, f}};
        case a_feel: return {{ArpMidiEffect::feel, f}};
        case a_octaves: return {{ArpMidiEffect::octaves, f + 1.0f}};
        case a_latch: return {{ArpMidiEffect::latch, f}};
        case a_ratemode: return {{ArpMidiEffect::rate_mode, std::min(f, static_cast<float>(ArpMidiEffect::rate_mod))}};
        default: break;
        }
        break;
    case MidiFxType::chord:
        switch (ctl) {
        case c_shape: return {{ChorderMidiEffect::shape, f}};
        case c_inversion: return {{ChorderMidiEffect::inversion, f}};
        case c_voicing: return {{ChorderMidiEffect::voicing, f}};
        case c_sync: return {{ChorderMidiEffect::strum_sync, f}};
        case c_direction: return {{ChorderMidiEffect::strum_dir, f}};
        default: break;
        }
        break;
    case MidiFxType::offset:
        if (ctl == o_units) {
            return {{OffsetMidiEffect::mode, f}};
        }
        break;
    case MidiFxType::glide:
        if (ctl == g_sync) {
            return {{GlideMidiEffect::sync, std::min(f, static_cast<float>(GlideMidiEffect::sync_count - 1))}};
        }
        if (ctl == g_hold) {
            return {{GlideMidiEffect::hold, std::min(f, 1.0f)}};
        }
        break;
    default: break;
    }
    return {};
}

MidiFxWrites midi_fx_set_value(MidiFxType type, std::size_t ctl, float value)
{
    const auto s = midi_fx_ctl_value_spec(type, ctl);
    const float v = std::clamp(value, s.min, s.max);
    switch (type) {
    case MidiFxType::arp:
        if (ctl == a_gate) {
            return {{ArpMidiEffect::gate, v / 100.0f}};
        }
        if (ctl == a_swing) {
            return {{ArpMidiEffect::swing, v / 100.0f}};
        }
        if (ctl == a_velocity) {
            return {{ArpMidiEffect::velocity, v / 100.0f}};
        }
        if (ctl == a_rate) {
            return {{ArpMidiEffect::division, std::round(v)}};
        }
        if (ctl == a_source) {
            return {{ArpMidiEffect::source, static_cast<float>(rate_source_at(v))}};
        }
        break;
    case MidiFxType::chord:
        if (ctl == c_strum) {
            return {{ChorderMidiEffect::strum, std::round(v)}};
        }
        if (ctl == c_tilt) {
            return {{ChorderMidiEffect::vel_tilt, v / 100.0f}};
        }
        break;
    case MidiFxType::offset:
        if (ctl == o_offset) {
            return {{OffsetMidiEffect::offset, std::round(v)}};
        }
        if (ctl == o_slide) {
            return {{OffsetMidiEffect::slide, std::round(v)}};
        }
        break;
    case MidiFxType::glide:
        if (ctl == g_time) {
            return {{GlideMidiEffect::time, std::round(v)}};
        }
        break;
    default: break;
    }
    return {};
}

std::size_t midi_fx_acting_control(MidiFxType type, std::size_t ctl, const MidiFxParams& p) noexcept
{
    return type == MidiFxType::arp && ctl == a_rate && midi_fx_rate_mod(type, p) ? a_source : ctl;
}

MidiFxWrites midi_fx_press_choice(MidiFxType type, std::size_t ctl, const MidiFxParams& p)
{
    if (ctl == a_rate && midi_fx_rate_mod(type, p)) {
        const int source = next_choice(static_cast<int>(arp_source(p)), ArpMidiEffect::source_count);
        return {{ArpMidiEffect::source, static_cast<float>(source)}};
    }
    if (type == MidiFxType::arp && ctl == a_rate) { // issue #437: the next step faster, round to 1 BAR
        const int next = next_choice(arp_division(p) - ArpMidiEffect::min_division, ArpMidiEffect::division_count);
        return {{ArpMidiEffect::division, static_cast<float>(next + ArpMidiEffect::min_division)}};
    }
    const int next = next_choice(midi_fx_ctl_state(type, ctl, p).index,
                                 static_cast<int>(midi_fx_ctl_choices(type, ctl).size()));
    return midi_fx_set_choice(type, ctl, next);
}

MidiFxWrites midi_fx_tap(MidiFxType type, std::size_t ctl, const MidiFxParams& p)
{
    if (type == MidiFxType::chord && ctl == c_capture) {
        return {{ChorderMidiEffect::capture, capture_armed(p) ? 0.0f : 1.0f}};
    }
    if (type == MidiFxType::offset) {
        const int step = iparam(p, OffsetMidiEffect::mode, 0, 1) == OffsetMidiEffect::octaves ? 12 : 1;
        const int shift = offset_shift(p);
        const int max = OffsetMidiEffect::max_offset;
        switch (ctl) {
        case o_down: return {{OffsetMidiEffect::offset, static_cast<float>(std::max(-max, shift - step))}};
        case o_up: return {{OffsetMidiEffect::offset, static_cast<float>(std::min(max, shift + step))}};
        case o_zero: return {{OffsetMidiEffect::offset, 0.0f}};
        default: break;
        }
    }
    return {};
}

MidiFxDetailLayout layout_midi_fx_detail(int width, MidiFxType type, bool rate_mod)
{
    using namespace midi_fx_detail;
    MidiFxDetailLayout l;
    const int h = frame::midi_fx_detail_height;
    l.head = Rect{8, top, head_w, h - top - bottom};
    const int x0 = 8 + head_w + 2 * gap;
    const int avail = std::max(0, width - x0 - 8);
    const auto controls = midi_fx_controls(type);
    int sum = 0;
    int shown = 0;
    for (std::size_t i = 0; i < controls.size(); ++i) {
        if (!control_hidden(type, i, rate_mod)) {
            sum += controls[i].width;
            ++shown;
        }
    }
    const int gaps = std::max(0, shown - 1) * gap;
    int x = x0;
    for (std::size_t i = 0; i < controls.size(); ++i) {
        if (control_hidden(type, i, rate_mod)) {
            l.controls.emplace_back();
            continue;
        }
        const auto& c = controls[i];
        int w = c.width;
        if (sum + gaps > avail && sum > 0) {
            w = std::max(min_target_px, (c.width * (avail - gaps)) / sum);
        }
        l.controls.push_back(Rect{x, top, w, row_h});
        x += w + gap;
    }
    const int strip_y = top + row_h + strip_gap;
    l.strip = Rect{x0, strip_y, avail, h - strip_y - bottom};
    return l;
}

std::vector<std::size_t> midi_fx_knob_controls(MidiFxType type, bool rate_mod)
{
    std::vector<std::size_t> out;
    const auto specs = midi_fx_controls(type);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (specs[i].kind != FxCtlKind::tap && !control_hidden(type, i, rate_mod)) {
            out.push_back(i); // tiles and choices (issue #239, ADR 0279); not CAPTURE, the nudges
        }
    }
    return out;
}

std::vector<StepSegment> step_segments(const MidiFxStepView& steps, std::size_t max)
{
    std::vector<StepSegment> out;
    const int n = steps.steps;
    if (n <= 0 || max == 0) {
        return out;
    }
    const int shown = std::min(n, static_cast<int>(max));
    int start = 0;
    if (n > shown) {
        start = std::clamp(static_cast<int>(steps.step) - shown / 2, 0, n - shown);
    }
    for (int i = start; i < start + shown; ++i) {
        StepSegment s;
        s.index = i;
        if (i < static_cast<int>(MidiFxStepView::pattern_capacity)) {
            if (const auto p = steps.pattern[static_cast<std::size_t>(i)]; p != 0) {
                s.note = note_name(p - 1);
            }
        }
        s.lit = steps.playing && i == steps.step;
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<std::string> midi_fx_strip_lines(const engine::MidiFxSlotStatus& slot, const MidiFxStepView& steps,
                                             const std::vector<std::uint8_t>& in, const std::vector<std::uint8_t>& out,
                                             std::string_view hint, std::span<const engine::ModulatorSettings> modulators)
{
    std::vector<std::string> lines;
    const std::string io = "IN " + notes_text(in, 6) + "  >  OUT " + notes_text(out, 8);
    switch (slot.type) {
    case MidiFxType::arp:
        if (midi_fx_resting(slot, modulators)) { // issue #306
            const auto source = arp_source(slot.params);
            lines.push_back(rate_source_text(source, {}) +
                            (modulators[source].type == engine::ModType::none ? " IS EMPTY" : " IS OFF") +
                            ": THE ARP RESTS");
        } else if (steps.playing && steps.steps > 0) {
            lines.push_back("STEP " + std::to_string(steps.step + 1) + "/" + std::to_string(steps.steps) + "  " +
                            note_name(steps.pitch));
        } else if (midi_fx_rate_mod(slot.type, slot.params) && !in.empty()) {
            lines.push_back("WAITING FOR " + rate_source_text(arp_source(slot.params), modulators) + " TO REACH 50%");
        } else if (slot.params.values[ArpMidiEffect::latch] >= 0.5f) {
            lines.push_back("LATCH ON: PLAY TO HOLD NOTES");
        } else {
            lines.push_back(in.empty() ? "PLAY NOTES TO ARPEGGIATE" : "WAITING FOR THE NEXT STEP");
        }
        break;
    case MidiFxType::chord: {
        if (capture_armed(slot.params)) {
            lines.emplace_back("PLAY A CHORD: IT BECOMES CUSTOM");
        } else {
            std::string iv = "CHORD";
            for (const int k : chord_intervals(slot.params)) {
                iv += " " + std::to_string(k);
            }
            lines.push_back(iv);
        }
        lines.push_back(io);
        break;
    }
    case MidiFxType::offset: {
        // "SHIFT +7 ST · SLIDE 80 MS": the shift, and how held notes follow it (ADR 0358).
        const auto shift = midi_fx_settings(slot.type, slot.params);
        lines.push_back("SHIFT " + shift.substr(0, shift.find(dot)) + std::string(dot) + "SLIDE " +
                        offset_slide_text(slot.params));
        lines.push_back(io);
        break;
    }
    case MidiFxType::glide:
        lines.push_back("MONO \xc2\xb7 SLIDE " + glide_time_text(slot.params) +
                        (glide_hold(slot.params) ? " \xc2\xb7 HOLD: A RELEASED NOTE SOUNDS ON" : ""));
        lines.push_back(hint.empty() ? io : std::string(hint) + ": PUT GLIDE LAST TO SLIDE THEM");
        break;
    default: lines.push_back(io); break;
    }
    return lines;
}

// ---------------------------------------------------------------------------
// MIDI learn

namespace {

constexpr std::string_view prefix = "midifx_";

bool known_key(std::string_view key) noexcept
{
    for (const auto type : midi_fx_addable) {
        if (midi_fx_control_index(type, key)) {
            return true;
        }
    }
    return false;
}

std::optional<std::size_t> number(std::string_view s) noexcept
{
    std::size_t v = 0;
    if (s.empty()) {
        return std::nullopt;
    }
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

} // namespace

std::string midi_fx_action_name(const MidiFxAction& a)
{
    std::string s(prefix);
    switch (a.kind) { // issue #234: the selected track's, never pinned
    case MidiFxAction::Kind::copy: return s + "copy";
    case MidiFxAction::Kind::paste: return s + "paste";
    case MidiFxAction::Kind::undo: return s + "undo";
    case MidiFxAction::Kind::print: return s + "print"; // issue #446
    default: break;
    }
    if (a.track) {
        const auto t = *a.track + 1;
        s += "t" + std::string(t < 10 ? "0" : "") + std::to_string(t) + "_";
    }
    switch (a.kind) {
    case MidiFxAction::Kind::bypass: return s + "bypass";
    case MidiFxAction::Kind::add: return s + "add";
    default: break;
    }
    s += "fx" + std::to_string(a.slot + 1) + "_";
    switch (a.kind) {
    case MidiFxAction::Kind::on: return s + "on";
    case MidiFxAction::Kind::open: return s + "open";
    default: return s + a.key;
    }
}

std::optional<MidiFxAction> parse_midi_fx_action(std::string_view name)
{
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(prefix.size());
    MidiFxAction a;
    if (name == "copy" || name == "paste" || name == "undo") { // issue #234 (ADR 0270): never pinned
        a.kind = name == "copy"    ? MidiFxAction::Kind::copy
                 : name == "paste" ? MidiFxAction::Kind::paste
                                   : MidiFxAction::Kind::undo;
        return a;
    }
    if (name == "print") { // issue #446: never pinned
        a.kind = MidiFxAction::Kind::print;
        return a;
    }
    if (name.size() > 4 && name[0] == 't' && name[3] == '_') {
        const auto t = number(name.substr(1, 2));
        if (!t || *t < 1 || *t > max_tracks) {
            return std::nullopt;
        }
        a.track = *t - 1;
        name.remove_prefix(4);
    }
    if (name == "bypass") {
        a.kind = MidiFxAction::Kind::bypass;
        return a;
    }
    if (name == "add") {
        a.kind = MidiFxAction::Kind::add;
        return a;
    }
    if (name.size() < 5 || !name.starts_with("fx") || name[3] != '_') {
        return std::nullopt;
    }
    const auto slot = number(name.substr(2, 1));
    if (!slot || *slot < 1 || *slot > midi_fx_slots) {
        return std::nullopt;
    }
    a.slot = *slot - 1;
    const auto rest = name.substr(4);
    if (rest == "on") {
        a.kind = MidiFxAction::Kind::on;
    } else if (rest == "open") {
        a.kind = MidiFxAction::Kind::open;
    } else if (known_key(rest)) {
        a.kind = MidiFxAction::Kind::control;
        a.key = std::string(rest);
    } else {
        return std::nullopt;
    }
    return a;
}

bool is_midi_fx_value_action(std::string_view name)
{
    const auto a = parse_midi_fx_action(name);
    return a && a->kind == MidiFxAction::Kind::control &&
           std::find(value_keys.begin(), value_keys.end(), a->key) != value_keys.end();
}

// ---------------------------------------------------------------------------
// Debug

std::optional<MidiFxDemo> parse_midi_fx_demo(std::string_view name)
{
    using T = MidiFxType;
    using Mode = MidiFxRowUi::Mode;
    MidiFxDemo d;
    d.name = std::string(name);
    const std::vector<T> three{T::arp, T::chord, T::offset};
    if (name == "empty") {
    } else if (name == "n1") {
        d.chain = {T::arp};
    } else if (name == "n2") {
        d.chain = {T::arp, T::chord};
        d.keys = {60, 64, 67};
        d.steps = true;
    } else if (name == "n3") {
        d.chain = three;
        d.keys = {60, 64, 67};
        d.steps = true;
    } else if (name == "n4") {
        d.chain = {T::arp, T::chord, T::offset, T::arp};
        d.params = {{0, {ArpMidiEffect::mode, 2.0f}}, {0, {ArpMidiEffect::octaves, 2.0f}},
                    {2, {OffsetMidiEffect::offset, 12.0f}}, {3, {ArpMidiEffect::latch, 1.0f}}};
        d.keys = {60, 64, 67};
        d.steps = true;
    } else if (name == "arp") {
        d.chain = {T::arp, T::chord};
        d.params = {{0, {ArpMidiEffect::mode, 2.0f}}, {0, {ArpMidiEffect::octaves, 2.0f}},
                    {0, {ArpMidiEffect::gate, 0.75f}}, {0, {ArpMidiEffect::swing, 0.58f}}};
        d.open = 0;
        d.steps = true;
        d.keys = {60, 64, 67};
    } else if (name == "print" || name == "printarmed") { // issue #446: "arp" with a clip
        d.chain = {T::arp, T::chord};
        d.params = {{0, {ArpMidiEffect::mode, 2.0f}}, {0, {ArpMidiEffect::octaves, 2.0f}},
                    {0, {ArpMidiEffect::gate, 0.75f}}, {0, {ArpMidiEffect::swing, 0.58f}}};
        d.steps = true;
        d.keys = {60, 64, 67};
        d.clip = true;
        d.print_armed = name == "printarmed";
    } else if (name == "print4") { // issue #446: n4 with a clip
        d.chain = {T::arp, T::chord, T::offset, T::arp};
        d.params = {{0, {ArpMidiEffect::mode, 2.0f}}, {0, {ArpMidiEffect::octaves, 2.0f}},
                    {2, {OffsetMidiEffect::offset, 12.0f}}, {3, {ArpMidiEffect::latch, 1.0f}}};
        d.keys = {60, 64, 67};
        d.steps = true;
        d.clip = true;
    } else if (name == "arpmod" || name == "arpmodoff") { // issue #306
        const bool off = name == "arpmodoff";
        d.chain = {T::arp, T::chord};
        d.params = {{0, {ArpMidiEffect::mode, 2.0f}},
                    {0, {ArpMidiEffect::octaves, 2.0f}},
                    {0, {ArpMidiEffect::velocity, 0.8f}},
                    {0, {ArpMidiEffect::rate_mode, static_cast<float>(ArpMidiEffect::rate_mod)}},
                    {0, {ArpMidiEffect::source, off ? 2.0f : 8.0f}}};
        auto lfo = engine::default_modulator_settings(engine::ModType::lfo);
        lfo.on = false;
        d.modulators = {{2, lfo}, {8, engine::default_modulator_settings(engine::ModType::step)}};
        d.open = 0;
        d.steps = true;
        d.keys = {60, 64, 67};
    } else if (name == "chord") {
        d.chain = {T::chord, T::offset};
        d.params = {{0, {ChorderMidiEffect::shape, 2.0f}}, {0, {ChorderMidiEffect::inversion, 1.0f}},
                    {0, {ChorderMidiEffect::strum, 20.0f}}, {0, {ChorderMidiEffect::vel_tilt, 0.4f}},
                    {1, {OffsetMidiEffect::offset, 12.0f}}};
        d.open = 0;
        d.keys = {60};
    } else if (name == "armed") {
        d.chain = {T::chord};
        d.params = {{0, {ChorderMidiEffect::capture, 1.0f}}};
        d.open = 0;
    } else if (name == "offset") {
        d.chain = {T::offset};
        d.params = {{0, {OffsetMidiEffect::offset, 7.0f}}};
        d.open = 0;
        d.keys = {60, 64};
    } else if (name == "off") {
        d.chain = three;
        d.off = {{1, false}};
        d.keys = {60};
        d.steps = true;
    } else if (name == "bypass") {
        d.chain = three;
        d.bypass = true;
        d.keys = {60};
    } else if (name == "latch") {
        d.chain = {T::arp, T::offset};
        d.params = {{0, {ArpMidiEffect::latch, 1.0f}}, {0, {ArpMidiEffect::mode, 2.0f}},
                    {0, {ArpMidiEffect::octaves, 2.0f}}};
        d.open = 0;
        d.steps = true;
    } else if (name == "edit") {
        d.chain = three;
        d.mode = Mode::edit;
        d.strip = 1;
    } else if (name == "add") {
        d.chain = {T::arp, T::chord};
        d.mode = Mode::add;
    } else if (name == "replace") {
        d.chain = three;
        d.mode = Mode::replace;
        d.strip = 1;
    } else if (name == "glide") {
        d.chain = {T::glide, T::arp};
        d.params = {{0, {GlideMidiEffect::time, 250.0f}}, {0, {GlideMidiEffect::hold, 1.0f}}};
        d.open = 0;
        d.keys = {60, 64};
    } else if (name == "pasteadd") { // issue #234: an ARP on the clipboard
        d.chain = {T::arp, T::chord};
        d.mode = Mode::add;
        d.clipboard = T::arp;
    } else if (name == "pasteedit") {
        d.chain = three;
        d.mode = Mode::edit;
        d.strip = 1;
        d.clipboard = T::arp;
    } else if (name == "pasted") {
        d.chain = three;
        d.keys = {60, 64, 67};
        d.steps = true; // the ARP in slot 1 stepping: something repaints every step
        d.clipboard = T::arp;
        d.paste_at = 1;
    } else if (name == "pasted4") {
        d.chain = {T::arp, T::chord, T::offset, T::chord};
        d.keys = {60, 64, 67};
        d.steps = true; // the ARP in slot 1 stepping: something repaints every step
        d.clipboard = T::arp;
        d.paste_at = 3;
    } else {
        return std::nullopt;
    }
    return d;
}

void demo_midi_fx_steps(ViewState& state, std::size_t track, double now_ms)
{
    if (track >= max_tracks) {
        return;
    }
    // UP-DN over C3 E3 G3, 2 octaves: 10 steps, a 1/16 at 120 BPM each.
    static constexpr std::array<std::uint8_t, 10> pattern{60, 64, 67, 72, 76, 79, 76, 72, 67, 64};
    auto& v = state.tracks[track].fx_steps[0];
    const auto step = static_cast<std::size_t>(std::max(0.0, now_ms) / 125.0) % pattern.size();
    v.steps = static_cast<std::uint16_t>(pattern.size());
    v.step = static_cast<std::uint16_t>(step);
    v.pitch = pattern[step];
    v.playing = true;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        v.pattern[i] = static_cast<std::uint8_t>(pattern[i] + 1);
    }
}

} // namespace pun::ui
