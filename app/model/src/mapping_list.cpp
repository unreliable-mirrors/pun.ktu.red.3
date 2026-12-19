// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/mapping_list.hpp>

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/top_bar.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <tuple>

namespace pun::ui {

namespace {

std::vector<std::string_view> split(std::string_view s, char sep)
{
    std::vector<std::string_view> out;
    for (;;) {
        const auto at = s.find(sep);
        out.push_back(s.substr(0, at));
        if (at == std::string_view::npos) {
            return out;
        }
        s.remove_prefix(at + 1);
    }
}

std::string upper(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

std::optional<int> number(std::string_view s) noexcept
{
    int v = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (s.empty() || error != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

bool is_pattern(std::string_view control) noexcept
{
    return control.find('*') != std::string_view::npos;
}

// ---------------------------------------------------------------------------
// The word table (ADR 0206): the learn names' parts as words.

struct Word {
    std::string_view part;
    std::string_view words;
};

// Whole names that read better as a phrase (the bar's actions, 0070).
constexpr std::array<Word, 22> whole_names{{
    {"undo", "UNDO"}, // issue #451 (ADR 0477): the set's UNDO and REDO
    {"redo", "REDO"},
    {"play", "PLAY"},
    {"stop", "STOP"},
    {"play_stop", "PLAY / STOP"},
    {"view", "VIEW INSTRUMENT / SCENES"},
    {"tempo_down", "TEMPO -"},
    {"tempo_up", "TEMPO +"},
    {"tap", "TAP TEMPO"},
    {"meter", "METER 4/4 / 3/4"}, // ADR 0323
    {"launch_q", "LAUNCH Q BAR / BEAT / NOW"}, // ADR 0404: the set's launch quantize
    {"click", "CLICK"},
    {"vis", "VIS FULL SCREEN"},
    {"panic", "PANIC"},
    {about_action, "ABOUT"}, // issue #401: opens ABOUT... on ABOUT
    {licence_action, "LICENCE"}, // issue #210: opens ABOUT... on its AGPLv3 tab (ADR 0421)
    {"help", "HELP"}, // issue #366: the manual for what is on screen
    {"manual", "MANUAL"}, // issue #382: the logo menu and the ? held
    {"ask", "ASK A QUESTION"},
    {"idea", "SUGGEST AN IDEA"},
    {"report_bug", "REPORT A BUG"},
    {"open_log", "OPEN LOG FOLDER"},
}};

// The families: a name's first part(s) (longest first where they overlap).
constexpr std::array<Word, 17> families{{
    {"trackfx_", "TRACK FX"},
    {"track_", "TRACK"},
    {"midifx_", "MIDI FX"},
    {"master_", "MASTER"},
    {"mod_macro_k", "MACRO KNOB K"},
    {"mod_", "MOD"},
    {"shape_", "SHAPE"},
    {"keymap_", "KEYMAP"}, // issue #201
    {"scene_", "SCENE"},
    {"chain_", "SONG CHAIN"},
    {"sound_", "SOUND IN"},
    {"recent_", "RECENT SOUNDS"},
    {"clip_", "CLIP"},
    {"vis_", "VIS"},
    {"tab_", "TAB"},
    {"hum_", "HUM"}, // issue #356: the hum preview
    {"fromset_", "FROM SET"}, // issue #450: the FROM SET panel
}};

// The parts that are not plain words, and the plain words in use. A part
// missing here is shown in capitals but is not "known" (a test lists them).
constexpr Word parts[] = {
    // Abbreviations and phrases.
    {"fdbk", "FEEDBACK"},
    {"thresh", "THRESHOLD"},
    {"tp", "TRUE PEAK"},
    {"hp", "HP"},
    {"lp", "LP"},
    {"sel", "SELECTED"},
    {"asn", "ASN"},
    {"prev", "PREV"},
    {"q", "QUANTISE"},
    {"trans", "TRANSPOSE"},
    {"1bit", "1-BIT"},
    {"crt", "CRT"},
    {"osc", "OSC"},
    {"rec", "REC"},
    {"fx", "FX"},
    {"lfo", "LFO"},
    {"env", "ENV"},
    {"fm", "FM"},
    {"xfade", "X-FADE"},
    {"bpm", "BPM"},
    {"ms", "MS"},
    {"pre", "PRE"},
    {"autogain", "AUTO GAIN"},
    {"ratemode", "RATE MODE"},
    {"oct", "OCTAVE"},
    {"vel", "VELOCITY"},
    {"reso", "RESONANCE"},
    {"sens", "SENSITIVITY"}, // issue #185: SLICES
    {"shot", "SHOT"},
    {"tapedrive", "TAPE DRIVE"}, // issue #193: LO-FI
    {"lowpass", "LOW-PASS"},
    {"highpass", "HIGH-PASS"},
    {"lowcut", "LOW CUT"}, {"lowgain", "LOW GAIN"}, {"lowfreq", "LOW FREQ"}, {"midgain", "MID GAIN"}, // issue #228: EQ
    {"midfreq", "MID FREQ"}, {"midq", "MID Q"}, {"highgain", "HIGH GAIN"}, {"highfreq", "HIGH FREQ"},
    {"keyhpf", "KEY HPF"}, // issue #257: COMP
    {"rr", "ROUND ROBIN"}, // issue #201: the keymap editor
    {"lo", "LO"}, {"hi", "HI"}, {"key", "KEY"}, {"axis", "AXIS"}, {"zone", "ZONE"}, {"audition", "AUDITION"},
    {"range", "RANGE"}, {"pattern", "PATTERN"}, {"replace", "REPLACE"}, {"done", "DONE"}, {"view", "VIEW"},
    {"pick", "PICK"}, {"split", "SPLIT"}, {"merge", "MERGE"}, {"delete", "DELETE"}, // issue #202
    {"list", "LIST"}, {"close", "CLOSE"}, {"turn", "TURN"}, {"tracks", "TRACKS"}, // issue #328: a cell's clip list
    {"hear", "HEAR"}, // issue #330: HEAR in the clip list
    {"hum", "HUM"}, {"scale", "SCALE"}, {"strength", "STRENGTH"}, {"again", "AGAIN"}, // issue #356: HUM TO CLIP
    {"sing", "SING"}, // issue #357: HUM's SING
    {"speech", "SPEECH"}, {"voice", "VOICE"}, {"language", "LANGUAGE"}, {"carrier", "CARRIER"}, // issue #353: SPEECH
    {"get", "GET"}, {"voices", "VOICES"}, // issue #394: GET VOICES...
    {"correct", "CORRECT"}, {"bands", "BANDS"}, {"blend", "BLEND"}, {"words", "WORDS"}, {"text", "TEXT"},
    {"vibrato", "VIBRATO"}, {"vib", "VIB"}, {"drift", "DRIFT"}, {"scoop", "SCOOP"}, // issue #413
    {"bright", "BRIGHT"}, {"breath", "BREATH"}, // issue #417
    {"early", "EARLY"}, // issue #416
    {"move", "MOVE"}, // issue #230: TRACK FX MOVE LEFT / RIGHT / UNDO
    {"duplicate", "DUPLICATE"}, // issue #233: TRACK DUPLICATE
    {"copy", "COPY"}, {"paste", "PASTE"}, // issue #231: TRACK FX COPY / PASTE
    {"now", "NOW"}, {"off", "OFF"}, {"ramp", "RAMP"}, // issue #340: a scene's TEMPO and RAMP
    {"other", "OTHER"}, {"over", "OVER"}, {"confirm", "CONFIRM"}, {"cancel", "CANCEL"}, {"midi", "MIDI"},
    {"clips", "CLIPS"}, {"row", "ROW"}, // issue #450: FROM SET
    // Plain words.
    {"slice", "SLICE"}, {"parts", "PARTS"}, {"grid", "GRID"}, {"choke", "CHOKE"}, {"info", "INFO"},
    {"age", "AGE"}, {"wow", "WOW"}, {"flutter", "FLUTTER"}, {"hiss", "HISS"}, {"crackle", "CRACKLE"},
    {"balance", "BALANCE"}, {"capture", "CAPTURE"}, {"cents", "CENTS"}, {"channels", "CHANNELS"}, // issue #295
    {"crossfade", "CROSSFADE"},
    {"direction", "DIRECTION"}, {"dither", "DITHER"}, {"envelope", "ENVELOPE"}, {"feedback", "FEEDBACK"},
    {"filter", "FILTER"}, {"fine", "FINE"}, {"free", "FREE"}, {"into", "INTO"}, {"inv", "INV"}, {"inversion", "INVERSION"},
    {"latch", "LATCH"}, {"nudge", "NUDGE"}, {"octaves", "OCTAVES"}, {"offset", "OFFSET"}, {"out", "OUT"},
    {"slide", "SLIDE"}, // ADR 0358: OFFSET's
    {"readout", "READOUT"}, {"rewind", "REWIND"}, {"slope", "SLOPE"}, {"sound", "SOUND"}, {"strum", "STRUM"},
    {"swing", "SWING"}, {"tape", "TAPE"}, {"tilt", "TILT"}, {"tone", "TONE"}, {"type", "TYPE"},
    {"units", "UNITS"}, {"voicing", "VOICING"}, {"wave", "WAVE"}, {"zero", "ZERO"},
    {"a", "A"}, {"add", "ADD"}, {"all", "ALL"}, {"amount", "AMOUNT"}, {"attack", "ATTACK"},
    {"auto", "AUTO"}, {"b", "B"}, {"bars", "BARS"}, {"bit", "BIT"}, {"bits", "BITS"},
    {"block", "BLOCK"}, {"bypass", "BYPASS"}, {"calm", "CALM"}, {"ceiling", "CEILING"},
    {"cell", "CELL"}, {"chord", "CHORD"}, {"clear", "CLEAR"}, {"click", "CLICK"}, {"clip", "CLIP"},
    {"colour", "COLOUR"}, {"comp", "COMP"}, {"context", "CONTEXT"}, {"count", "COUNT"},
    {"cue", "CUE"}, {"cutoff", "CUTOFF"}, {"damp", "DAMP"}, {"decay", "DECAY"}, {"default", "DEFAULT"}, {"delay", "DELAY"},
    {"depth", "DEPTH"}, {"division", "DIVISION"}, {"double", "DOUBLE"}, {"down", "DOWN"},
    {"drive", "DRIVE"}, {"edit", "EDIT"}, {"end", "END"}, {"every", "EVERY"}, {"export", "EXPORT"},
    {"feel", "FEEL"}, {"file", "FILE"}, {"follow", "FOLLOW"}, {"freeze", "FREEZE"}, {"from", "FROM"},
    {"gain", "GAIN"}, {"gate", "GATE"}, {"gif", "GIF"}, {"glide", "GLIDE"}, {"half", "HALF"},
    {"height", "HEIGHT"}, {"high", "HIGH"}, {"hold", "HOLD"}, {"import", "IMPORT"}, {"in", "IN"}, {"input", "INPUT"},
    {"install", "INSTALL"}, {"instruments", "INSTRUMENTS"}, {"intensity", "INTENSITY"}, {"keep", "KEEP"}, {"knee", "KNEE"}, {"lane", "LANE"},
    {"last", "LAST"}, {"launch", "LAUNCH"}, {"left", "LEFT"}, {"length", "LENGTH"},
    {"level", "LEVEL"}, {"limit", "LIMIT"}, {"load", "LOAD"}, {"look", "LOOK"},
    {"lookahead", "LOOKAHEAD"}, {"loop", "LOOP"}, {"low", "LOW"}, {"macro", "MACRO"},
    {"makeup", "MAKEUP"}, {"master", "MASTER"}, {"mine", "MINE"}, {"mix", "MIX"}, {"mode", "MODE"},
    {"modulators", "MODULATORS"}, {"monitor", "MONITOR"}, {"mono", "MONO"}, {"mute", "MUTE"},
    {"new", "NEW"}, {"next", "NEXT"}, {"note", "NOTE"}, {"on", "ON"}, {"one", "ONE"},
    {"op", "OP"}, {"open", "OPEN"}, {"pack", "PACK"}, {"page", "PAGE"}, {"palette", "PALETTE"}, {"pan", "PAN"}, {"phase", "PHASE"},
    {"pickup", "PICKUP"}, {"ping", "PING"}, {"pitch", "PITCH"}, {"play", "PLAY"},
    {"previous", "PREVIOUS"},
    {"put", "PUT"}, {"random", "RANDOM"}, {"rate", "RATE"}, {"ratio", "RATIO"}, {"recent", "RECENT"},
    {"redo", "REDO"}, {"release", "RELEASE"}, {"remove", "REMOVE"}, {"render", "RENDER"}, {"resume", "RESUME"},
    {"retrigger", "RETRIGGER"}, {"return", "RETURN"}, {"reverb", "REVERB"}, {"right", "RIGHT"},
    {"root", "ROOT"}, {"route", "ROUTE"}, {"rows", "ROWS"}, {"save", "SAVE"}, {"scene", "SCENE"}, {"scroll", "SCROLL"}, {"seed", "SEED"},
    {"select", "SELECT"}, {"selected", "SELECTED"}, {"send", "SEND"}, {"set", "SET"},
    {"shape", "SHAPE"}, {"share", "SHARE"}, {"shift", "SHIFT"}, {"size", "SIZE"}, {"slot", "SLOT"},
    {"smooth", "SMOOTH"}, {"smoothing", "SMOOTHING"}, {"solo", "SOLO"}, {"sounds", "SOUNDS"}, {"source", "SOURCE"}, {"spectrum", "SPECTRUM"},
    {"start", "START"}, {"step", "STEP"},
    {"stop", "STOP"}, {"strip", "STRIP"}, {"sustain", "SUSTAIN"}, {"sync", "SYNC"}, {"tail", "TAIL"},
    {"target", "TARGET"}, {"targets", "TARGETS"}, {"tempo", "TEMPO"}, {"time", "TIME"}, {"to", "TO"},
    {"track", "TRACK"}, {"trigger", "TRIGGER"}, {"two", "TWO"}, {"undo", "UNDO"}, {"up", "UP"},
    {"value", "VALUE"}, {"vari", "VARI"}, {"varispeed", "VARISPEED"}, {"velocity", "VELOCITY"}, {"warp", "WARP"}, {"width", "WIDTH"}, {"zoom", "ZOOM"},
};

std::optional<std::string_view> part_words(std::string_view part)
{
    for (const auto& w : parts) {
        if (w.part == part) {
            return w.words;
        }
    }
    return std::nullopt;
}

// A numbered part: "t03" -> "TRACK 3", "fx2" -> "SLOT 2", "m07" -> "M7",
// "v01" -> "VALUE 1", "12" -> "12".
std::optional<std::string> numbered(std::string_view part)
{
    if (const auto n = number(part)) {
        return std::to_string(*n);
    }
    struct Prefix {
        std::string_view letters;
        std::string_view words;
    };
    static constexpr std::array<Prefix, 4> prefixes{{{"fx", "SLOT "}, {"t", "TRACK "}, {"m", "M"}, {"v", "VALUE "}}};
    for (const auto& p : prefixes) {
        if (part.size() > p.letters.size() && part.starts_with(p.letters)) {
            if (const auto n = number(part.substr(p.letters.size()))) {
                return std::string(p.words) + std::to_string(*n);
            }
        }
    }
    return std::nullopt;
}

void append(std::string& s, std::string_view words)
{
    if (words.empty()) {
        return;
    }
    if (!s.empty()) {
        s += ' ';
    }
    s += words;
}

// "midi:ch1:..." -> 1; "*" -> 0 (any); nothing -> -1.
int channel_of(std::string_view segment)
{
    if (segment == "*") {
        return 0;
    }
    if (segment.starts_with("ch")) {
        if (const auto n = number(segment.substr(2))) {
            return *n;
        }
    }
    return -1;
}

const engine::Mapping& defaults()
{
    static const engine::Mapping m = engine::default_mapping();
    return m;
}

// The sort key of a learned row: MIDI, then keys, then anything else; by
// channel, by kind (note, CC, pitch, pressure), by number.
std::tuple<int, int, int, int, std::string> sort_key(std::string_view control)
{
    const auto s = split(control, ':');
    if (s[0] == "midi" && s.size() >= 3) {
        const int ch = channel_of(s[1]);
        int kind = 4;
        if (s[2] == "note") {
            kind = 0;
        } else if (s[2] == "cc") {
            kind = 1;
        } else if (s[2] == "pitch") {
            kind = 2;
        } else if (s[2] == "pressure") {
            kind = 3;
        }
        const int n = s.size() >= 4 ? number(s[3]).value_or(-1) : -1;
        return {0, ch <= 0 ? 99 : ch, kind, n, std::string(control)};
    }
    if (s[0] == "key") {
        return {1, 0, 0, 0, std::string(control)};
    }
    return {2, 0, 0, 0, std::string(control)};
}

MappingRow row_of(const engine::Binding& b, bool learned)
{
    MappingRow r;
    r.control = b.control;
    r.control_text = control_words(b.control);
    if ((b.action.type == engine::ActionType::panic || b.action.type == engine::ActionType::panic_hold) &&
        b.action.presses >= 2) {
        // A double press: KEY ESC ESC.
        const auto s = split(b.control, ':');
        if (s[0] == "key" && s.size() == 2) {
            r.control_text += " " + learn_tag_text(b.control);
        } else {
            r.control_text += " TWICE";
        }
    }
    r.action_text = action_words(b.action);
    if (b.action.type == engine::ActionType::app) {
        r.app = b.action.app;
    } else if (b.action.type == engine::ActionType::launch_scene) {
        r.app = "scene_launch_" + std::to_string(b.action.scene);
    } else if (b.action.type == engine::ActionType::panic) {
        r.app = std::string(bar_action::panic);
    }
    r.learned = learned;
    return r;
}

} // namespace

std::string control_words(std::string_view control, bool parens)
{
    const auto s = split(control, ':');
    if (s[0] == "midi" && s.size() >= 3) {
        std::string what;
        if (s[2] == "note" && s.size() >= 4) {
            const auto n = number(s[3]);
            what = s[3] == "*" ? std::string("ANY NOTE") : n ? note_name(*n) : "NOTE " + upper(s[3]);
        } else if (s[2] == "cc" && s.size() >= 4) {
            what = s[3] == "*" ? std::string("ANY CC") : "CC " + upper(s[3]);
        } else if (s[2] == "pitch") {
            what = "PITCH BEND";
        } else if (s[2] == "pressure") {
            what = "PRESSURE";
        } else {
            what = upper(s[2]);
        }
        const int ch = channel_of(s[1]);
        const std::string channel = ch == 0 ? std::string("ANY CH") : ch > 0 ? "CH" + std::to_string(ch) : upper(s[1]);
        return parens ? what + " (" + channel + ")" : what + " " + channel;
    }
    if (s[0] == "key" && s.size() == 2) {
        return "KEY " + learn_tag_text(control);
    }
    return upper(control);
}

ActionWords app_action_words(std::string_view app)
{
    for (const auto& w : whole_names) {
        if (w.part == app) {
            return {std::string(w.words), true};
        }
    }
    ActionWords out;
    // Issue #253: a pack's tab, by its key ("sound_sounds_pack_lo-fi" ->
    // "SOUND IN SOUNDS PACK LO-FI").
    if (constexpr std::string_view pack_prefix = "sound_sounds_pack_"; app.starts_with(pack_prefix)) {
        const auto key = app.substr(pack_prefix.size());
        out.text = "SOUND IN SOUNDS PACK";
        append(out.text, upper(key));
        out.known = !key.empty() && key.find('_') == std::string_view::npos;
        return out;
    }
    std::string_view rest = app;
    bool family = false;
    for (const auto& f : families) {
        if (rest.starts_with(f.part)) {
            rest.remove_prefix(f.part.size());
            if (f.part == "mod_macro_k") {
                // "mod_macro_k1" -> "MACRO KNOB K1".
                out.text = std::string(f.words) + std::string(rest);
                out.known = number(rest).has_value();
                return out;
            }
            out.text = f.words;
            family = true;
            break;
        }
    }
    if (!family) {
        out.known = false;
    }
    if (rest.empty()) {
        return out;
    }
    for (const auto part : split(rest, '_')) {
        if (const auto w = part_words(part)) {
            append(out.text, *w);
        } else if (const auto n = numbered(part)) {
            append(out.text, *n);
        } else {
            append(out.text, upper(part));
            out.known = false;
        }
    }
    return out;
}

std::string action_words(const engine::Action& a)
{
    using T = engine::ActionType;
    switch (a.type) {
    case T::play_note: return a.note < 0 ? std::string("PLAYS NOTES") : "NOTE " + note_name(a.note);
    case T::octave_shift: return "OCTAVE " + std::string(a.octave_delta > 0 ? "+" : "") + std::to_string(a.octave_delta);
    case T::set_parameter: return "NOT MAPPED";
    case T::launch_scene: return app_action_words("scene_launch_" + std::to_string(a.scene)).text;
    case T::panic: return "PANIC";
    case T::panic_hold: return "PANIC HOLD";
    case T::app: return app_action_words(a.app).text;
    }
    return {};
}

bool is_default_binding(const engine::Binding& binding)
{
    const auto& d = defaults().bindings;
    return std::find(d.begin(), d.end(), binding) != d.end();
}

MappingList list_mappings(const engine::Mapping& mapping)
{
    MappingList list;
    for (const auto& b : mapping.bindings) {
        if (is_default_binding(b)) {
            list.defaults.push_back(row_of(b, false));
        } else {
            list.learned.push_back(row_of(b, true));
        }
    }
    std::stable_sort(list.learned.begin(), list.learned.end(),
                     [](const MappingRow& x, const MappingRow& y) { return sort_key(x.control) < sort_key(y.control); });
    return list;
}

const engine::Binding* resolve_binding(const engine::Mapping& mapping, std::string_view control)
{
    for (const auto& b : mapping.bindings) {
        if (!is_pattern(b.control) && b.control == control) {
            return &b;
        }
    }
    for (const auto& b : mapping.bindings) {
        if (is_pattern(b.control) && engine::control_matches(b.control, control)) {
            return &b;
        }
    }
    return nullptr;
}

ControlInfo find_control(const engine::Mapping& mapping, std::string_view control)
{
    ControlInfo info;
    info.control = control;
    info.control_text = control_words(control, true);
    const auto* b = resolve_binding(mapping, control);
    if (b == nullptr || b->action.type == engine::ActionType::set_parameter) {
        info.kind = ControlInfo::Kind::not_mapped;
        info.line = info.control_text + " NOT MAPPED";
        return info;
    }
    if (b->action.type == engine::ActionType::play_note && b->action.note < 0) {
        info.kind = ControlInfo::Kind::plays_notes;
        info.line = info.control_text + " PLAYS NOTES";
        return info;
    }
    const bool learned = !is_default_binding(*b);
    info.kind = learned ? ControlInfo::Kind::learned : ControlInfo::Kind::builtin;
    const auto row = row_of(*b, learned);
    info.action_text = row.action_text;
    info.app = row.app;
    info.line = info.control_text + " " + std::string(mapping_arrow) + " " + info.action_text + (learned ? "" : " (DEFAULT)");
    return info;
}

engine::Mapping forget_control(engine::Mapping mapping, std::string_view control)
{
    std::erase_if(mapping.bindings,
                  [&](const engine::Binding& b) { return b.control == control && !is_default_binding(b); });
    return mapping;
}

engine::Mapping clear_learned(engine::Mapping mapping)
{
    mapping.bindings = defaults().bindings;
    return mapping;
}

engine::Mapping reset_mapping()
{
    return engine::default_mapping();
}

std::size_t learned_count(const engine::Mapping& mapping)
{
    return static_cast<std::size_t>(
        std::count_if(mapping.bindings.begin(), mapping.bindings.end(),
                      [](const engine::Binding& b) { return !is_default_binding(b); }));
}

std::optional<std::string> notes_taken_warning(const engine::Mapping& before, std::string_view control)
{
    const auto s = split(control, ':');
    if (s.size() != 4 || s[0] != "midi" || s[2] != "note") {
        return std::nullopt;
    }
    const auto n = number(s[3]);
    const auto* b = resolve_binding(before, control);
    if (!n || b == nullptr || b->action.type != engine::ActionType::play_note) {
        return std::nullopt;
    }
    return note_name(*n) + " WON'T PLAY NOTES ANY MORE";
}

} // namespace pun::ui
