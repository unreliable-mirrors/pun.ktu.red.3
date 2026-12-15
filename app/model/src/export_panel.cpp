// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/export_panel.hpp>

#include <pun/ui/song_chain.hpp>
#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>

namespace pun::ui {

namespace {

constexpr std::array<std::string_view, export_range_count> range_words{"SONG", "FROM SEL", "STEP", "SCENE"};
constexpr std::array<std::string_view, export_format_count> format_words{"WAV 16", "WAV 24", "WAV 32F", "FLAC 16",
                                                                         "FLAC 24", "MP3 320", "OPUS 128", "OPUS 192",
                                                                         "OPUS 256"};
constexpr std::array<std::string_view, export_rate_count> rate_words{"SET", "44.1", "48", "96"};
constexpr std::array<std::string_view, export_tail_count> tail_words{"OFF", "2 S", "4 S", "UNTIL SILENCE"};

// The settings file's values.
constexpr std::array<std::string_view, export_range_count> range_keys{"song", "from_sel", "step", "scene"};
constexpr std::array<std::string_view, export_format_count> format_keys{"wav16", "wav24", "wav32f", "flac16", "flac24",
                                                                        "mp3_320", "opus128", "opus192", "opus256"};
constexpr std::array<std::string_view, export_rate_count> rate_keys{"set", "44100", "48000", "96000"};
constexpr std::array<std::string_view, export_tail_count> tail_keys{"off", "2", "4", "until_silence"};

template <typename E, std::size_t N>
std::string_view word(const std::array<std::string_view, N>& words, E e) noexcept
{
    const auto i = static_cast<std::size_t>(e);
    return i < N ? words[i] : std::string_view{};
}

template <typename E, std::size_t N>
std::optional<E> find(const std::array<std::string_view, N>& keys, std::string_view v) noexcept
{
    for (std::size_t i = 0; i < N; ++i) {
        if (keys[i] == v) {
            return static_cast<E>(i);
        }
    }
    return std::nullopt;
}

std::string_view trim(std::string_view s) noexcept
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

std::optional<bool> parse_bool(std::string_view v) noexcept
{
    if (v == "1" || v == "on" || v == "true") {
        return true;
    }
    if (v == "0" || v == "off" || v == "false") {
        return false;
    }
    return std::nullopt;
}

// UTF-8 characters in s.
std::size_t chars(std::string_view s) noexcept
{
    std::size_t n = 0;
    for (const char c : s) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
            ++n;
        }
    }
    return n;
}

// The last `n` UTF-8 characters of s.
std::string_view last_chars(std::string_view s, std::size_t n) noexcept
{
    std::size_t count = 0;
    std::size_t i = s.size();
    while (i > 0 && count < n) {
        --i;
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            ++count;
        }
    }
    return s.substr(i);
}

} // namespace

std::string_view export_range_word(ExportRangeChoice c) noexcept
{
    return word(range_words, c);
}
std::string_view export_format_word(ExportFormatChoice c) noexcept
{
    return word(format_words, c);
}
std::string_view export_rate_word(ExportRateChoice c) noexcept
{
    return word(rate_words, c);
}
std::string_view export_tail_word(ExportTailChoice c) noexcept
{
    return word(tail_words, c);
}

bool export_is_flac(ExportFormatChoice c) noexcept
{
    return c == ExportFormatChoice::flac16 || c == ExportFormatChoice::flac24;
}

bool export_is_mp3(ExportFormatChoice c) noexcept { return c == ExportFormatChoice::mp3_320; }

bool export_is_opus(ExportFormatChoice c) noexcept { return export_opus_kbps(c) != 0; }

bool export_is_lossy(ExportFormatChoice c) noexcept { return export_is_mp3(c) || export_is_opus(c); }

int export_opus_kbps(ExportFormatChoice c) noexcept
{
    switch (c) {
    case ExportFormatChoice::opus128: return 128;
    case ExportFormatChoice::opus192: return 192;
    case ExportFormatChoice::opus256: return 256;
    default: return 0;
    }
}

int export_format_bits(ExportFormatChoice c) noexcept
{
    switch (c) {
    case ExportFormatChoice::wav16:
    case ExportFormatChoice::flac16: return 16;
    case ExportFormatChoice::wav24:
    case ExportFormatChoice::flac24: return 24;
    case ExportFormatChoice::wav32f:
    case ExportFormatChoice::mp3_320:
    case ExportFormatChoice::opus128:
    case ExportFormatChoice::opus192:
    case ExportFormatChoice::opus256: return 32;
    }
    return 24;
}

double export_rate_hz(ExportRateChoice c) noexcept
{
    switch (c) {
    case ExportRateChoice::set: return 0.0;
    case ExportRateChoice::r44100: return 44100.0;
    case ExportRateChoice::r48000: return 48000.0;
    case ExportRateChoice::r96000: return 96000.0;
    }
    return 0.0;
}

ExportRateChoice export_effective_rate(ExportFormatChoice format, ExportRateChoice rate) noexcept
{
    if (export_is_opus(format)) {
        return ExportRateChoice::r48000;
    }
    return export_is_mp3(format) && rate == ExportRateChoice::r96000 ? ExportRateChoice::r48000 : rate;
}

std::string_view export_rate_reason(ExportFormatChoice format, ExportRateChoice rate) noexcept
{
    if (export_effective_rate(format, rate) == rate) {
        return {};
    }
    return export_is_opus(format) ? std::string_view("ONLY 48") : std::string_view("MAX 48");
}

std::string export_rate_note(const ExportChoices& choices, double set_rate, double out_rate)
{
    if (!export_is_lossy(choices.format) || choices.rate != ExportRateChoice::set || !(set_rate > 0.0) ||
        std::llround(set_rate) == std::llround(out_rate)) {
        return {};
    }
    const auto khz = [](double hz) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.6g", hz / 1000.0);
        return std::string(buf);
    };
    const std::string format = export_is_opus(choices.format) ? "OPUS" : "MP3";
    return format + " AT " + khz(out_rate) + " KHZ (SET IS " + khz(set_rate) + ")";
}

double export_tail_seconds(ExportTailChoice c) noexcept
{
    switch (c) {
    case ExportTailChoice::s2: return 2.0;
    case ExportTailChoice::s4: return 4.0;
    case ExportTailChoice::off:
    case ExportTailChoice::until_silence: return 0.0;
    }
    return 0.0;
}

// ---------------------------------------------------------------------------
// The settings file

std::string export_choices_text(const ExportChoices& c)
{
    std::string s;
    s += "range=" + std::string(word(range_keys, c.range)) + "\n";
    s += "format=" + std::string(word(format_keys, c.format)) + "\n";
    s += "rate=" + std::string(word(rate_keys, c.rate)) + "\n";
    s += "tail=" + std::string(word(tail_keys, c.tail)) + "\n";
    s += std::string("stems=") + (c.stems ? "1" : "0") + "\n";
    s += std::string("normalize=") + (c.normalize ? "1" : "0") + "\n";
    return s;
}

ExportChoices parse_export_choices(std::string_view text)
{
    ExportChoices c;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        const auto line = trim(text.substr(0, nl));
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const auto key = trim(line.substr(0, eq));
        const auto value = trim(line.substr(eq + 1));
        if (key == "range") {
            c.range = find<ExportRangeChoice>(range_keys, value).value_or(c.range);
        } else if (key == "format") {
            c.format = find<ExportFormatChoice>(format_keys, value).value_or(c.format);
        } else if (key == "rate") {
            c.rate = find<ExportRateChoice>(rate_keys, value).value_or(c.rate);
        } else if (key == "tail") {
            c.tail = find<ExportTailChoice>(tail_keys, value).value_or(c.tail);
        } else if (key == "stems") {
            c.stems = parse_bool(value).value_or(c.stems);
        } else if (key == "normalize") {
            c.normalize = parse_bool(value).value_or(c.normalize);
        }
    }
    return c;
}

// ---------------------------------------------------------------------------
// What is offered now

ExportRangeOptions export_range_options(ExportRangeChoice chosen, bool chain_empty, bool selected, bool has_scene,
                                        bool running)
{
    ExportRangeOptions o;
    const auto set = [&](ExportRangeChoice c, bool offered, std::string reason) {
        const auto i = static_cast<std::size_t>(c);
        o.offered[i] = offered;
        o.reasons[i] = offered ? std::string() : std::move(reason);
    };
    set(ExportRangeChoice::song, !chain_empty, "NO CHAIN");
    set(ExportRangeChoice::from_sel, !chain_empty && selected, chain_empty ? "NO CHAIN" : "NO STEP");
    set(ExportRangeChoice::step, !chain_empty && selected, chain_empty ? "NO CHAIN" : "NO STEP");
    set(ExportRangeChoice::scene, has_scene, "NO SCENE");
    if (o.offered[static_cast<std::size_t>(chosen)]) {
        o.effective = chosen;
    } else {
        o.effective = chain_empty ? ExportRangeChoice::scene : ExportRangeChoice::song;
    }
    const bool can = o.offered[static_cast<std::size_t>(o.effective)];
    o.can_render = can && !running;
    if (running) {
        o.render_reason = "EXPORTING";
    } else if (!can) {
        o.render_reason = "NOTHING TO EXPORT";
    }
    return o;
}

double export_range_seconds(ExportRangeChoice effective, const ViewModel& model, std::optional<std::size_t> selected,
                            engine::SceneId scene, std::uint32_t scene_bars)
{
    constexpr auto all = std::numeric_limits<std::size_t>::max();
    switch (effective) {
    case ExportRangeChoice::song: return model.chain_timeline(0, all).seconds();
    case ExportRangeChoice::from_sel: return selected ? model.chain_timeline(*selected, all).seconds() : 0.0;
    case ExportRangeChoice::step: return selected ? model.chain_timeline(*selected, 1).seconds() : 0.0;
    case ExportRangeChoice::scene: return model.scene_timeline(scene, scene_bars).seconds();
    }
    return 0.0;
}

std::string export_length_text(double music_seconds, ExportTailChoice tail)
{
    const double s = std::max(0.0, music_seconds) + export_tail_seconds(tail);
    std::string t = clock_text(s);
    if (tail == ExportTailChoice::until_silence) {
        t += " + TAIL";
    }
    return t;
}

std::string export_size_text(std::uint64_t bytes, bool approximate)
{
    constexpr double kb = 1024.0;
    constexpr double mb = kb * 1024.0;
    constexpr double gb = mb * 1024.0;
    const auto b = static_cast<double>(bytes);
    char buf[32];
    if (b >= gb) {
        std::snprintf(buf, sizeof buf, "%.1f GB", b / gb);
    } else if (b >= mb) {
        std::snprintf(buf, sizeof buf, "%.0f MB", std::max(1.0, std::round(b / mb)));
    } else {
        std::snprintf(buf, sizeof buf, "%.0f KB", std::max(1.0, std::ceil(b / kb)));
    }
    return (approximate ? std::string("~") : std::string()) + buf;
}

double export_estimate_seconds(double music_seconds, ExportTailChoice tail) noexcept
{
    double s = std::max(0.0, music_seconds) + export_tail_seconds(tail);
    if (tail == ExportTailChoice::until_silence) {
        s += engine::ExportTail::silence_hold_seconds;
    }
    return s;
}

std::string export_bars_text(std::uint32_t bars)
{
    return std::to_string(bars) + (bars == 1 ? " BAR" : " BARS");
}

std::uint32_t export_bars_after(std::uint32_t bars, int delta) noexcept
{
    const long long v = static_cast<long long>(bars) + delta;
    return static_cast<std::uint32_t>(std::clamp<long long>(v, 1, export_max_bars));
}

std::string shorten_folder(std::string_view folder, std::size_t max_chars)
{
    if (chars(folder) <= max_chars) {
        return std::string(folder);
    }
    // The root: "C:\" or "\\server\share\".
    std::size_t root_end = 0;
    if (folder.size() >= 3 && folder[1] == ':' && (folder[2] == '\\' || folder[2] == '/')) {
        root_end = 3;
    } else if (folder.starts_with("\\\\")) {
        const auto a = folder.find_first_of("\\/", 2);
        const auto b = a == std::string_view::npos ? a : folder.find_first_of("\\/", a + 1);
        root_end = b == std::string_view::npos ? 0 : b + 1;
    }
    const std::string_view root = folder.substr(0, root_end);
    const std::string_view rest = folder.substr(root_end);
    const std::string dots = "...\\";
    // The last folders that fit after the root and "...\".
    std::string_view tail;
    std::size_t at = rest.size();
    for (;;) {
        const auto sep = at == 0 ? std::string_view::npos : rest.find_last_of("\\/", at - 1);
        const std::size_t from = sep == std::string_view::npos ? 0 : sep + 1;
        const auto candidate = rest.substr(from);
        if (!tail.empty() && chars(root) + dots.size() + chars(candidate) > max_chars) {
            break;
        }
        tail = candidate;
        if (sep == std::string_view::npos || sep == 0) {
            break;
        }
        at = sep;
    }
    std::string out = std::string(root) + dots + std::string(tail);
    if (chars(out) > max_chars) {
        // The last folder alone is too long: its end.
        const std::size_t keep = max_chars > chars(root) + dots.size() ? max_chars - chars(root) - dots.size() : 1;
        out = std::string(root) + dots + std::string(last_chars(tail, keep));
    }
    return out;
}

std::string export_solo_note(bool any_solo)
{
    return any_solo ? "SOLO ON" : "";
}

std::string export_stems_note(bool stems, bool master_comp_on, bool master_limit_on, bool lossy)
{
    if (!stems || lossy || (!master_comp_on && !master_limit_on)) {
        return {};
    }
    const char* what = master_comp_on && master_limit_on ? "COMP AND LIMIT" : (master_comp_on ? "COMP" : "LIMIT");
    return std::string("MASTER ") + what + " ON: THE STEMS ADD UP TO THE MASTER'S INPUT";
}

// ---------------------------------------------------------------------------
// The render

engine::ExportSettings export_render_settings(const ExportChoices& choices, ExportRangeChoice effective,
                                              std::optional<std::size_t> selected, engine::SceneId scene,
                                              std::uint32_t scene_bars, double set_rate)
{
    engine::ExportSettings s;
    switch (effective) {
    case ExportRangeChoice::song: s.range = engine::ExportRange::song(); break;
    case ExportRangeChoice::from_sel: s.range = engine::ExportRange::from_step(selected.value_or(0)); break;
    case ExportRangeChoice::step: s.range = engine::ExportRange::step_alone(selected.value_or(0)); break;
    case ExportRangeChoice::scene: s.range = engine::ExportRange::scene_bars(scene, scene_bars); break;
    }
    switch (choices.tail) {
    case ExportTailChoice::off: s.tail = engine::ExportTail::off(); break;
    case ExportTailChoice::s2:
    case ExportTailChoice::s4: s.tail = engine::ExportTail::fixed(export_tail_seconds(choices.tail)); break;
    case ExportTailChoice::until_silence: s.tail = engine::ExportTail::until_silence(); break;
    }
    s.sample_rate = set_rate > 0.0 ? set_rate : 48000.0;
    s.stems = choices.stems;
    return s;
}

std::vector<ExportTrackName> export_track_names(const engine::SetRow& row, std::size_t tracks)
{
    std::vector<ExportTrackName> names(tracks);
    std::vector<bool> named(tracks, false);
    for (std::size_t p = 0; p < row.tracks.size(); ++p) {
        const auto t = row.tracks[p].track;
        if (t >= tracks || named[t]) {
            continue;
        }
        named[t] = true;
        names[t].number = static_cast<int>(p + 1);
        names[t].name = row.tracks[p].name.empty() ? "TRACK " + track_number(p) : row.tracks[p].name;
    }
    for (std::size_t t = 0; t < tracks; ++t) {
        if (!named[t]) {
            names[t].number = static_cast<int>(t + 1);
            names[t].name = "TRACK " + track_number(t);
        }
    }
    return names;
}

int export_percent(const ExportRunProgress& p) noexcept
{
    const double render =
        p.frames_total > 0 ? std::clamp(static_cast<double>(p.frames_done) / static_cast<double>(p.frames_total), 0.0, 1.0)
                           : 0.0;
    double f = 0.0;
    switch (p.phase) {
    case ExportJobPhase::idle:
    case ExportJobPhase::preparing: f = 0.0; break;
    case ExportJobPhase::rendering: f = p.two_pass ? 0.8 * render : render; break;
    case ExportJobPhase::writing: f = p.two_pass ? 0.8 + 0.2 * std::clamp<double>(p.write_fraction, 0.0, 1.0) : 1.0; break;
    case ExportJobPhase::finished: f = 1.0; break;
    }
    // 100 only once it is finished.
    const int pct = static_cast<int>(std::floor(f * 100.0));
    return p.phase == ExportJobPhase::finished ? 100 : std::min(pct, 99);
}

float export_fill(const ExportRunProgress& p) noexcept
{
    if (p.phase == ExportJobPhase::idle) {
        return 0.0f;
    }
    if (p.phase == ExportJobPhase::preparing) {
        return p.prepare_total > 0
                   ? static_cast<float>(std::min(p.prepare_done, p.prepare_total)) / static_cast<float>(p.prepare_total)
                   : 0.0f;
    }
    return static_cast<float>(export_percent(p)) / 100.0f;
}

std::string export_render_text(const ExportRunProgress& p)
{
    switch (p.phase) {
    case ExportJobPhase::idle: return "RENDER";
    case ExportJobPhase::preparing:
        return "PREPARING " + std::to_string(std::min(p.prepare_done, p.prepare_total)) + "/" +
               std::to_string(p.prepare_total);
    case ExportJobPhase::rendering:
    case ExportJobPhase::writing:
    case ExportJobPhase::finished: return "RENDER " + std::to_string(export_percent(p)) + "%";
    }
    return "RENDER";
}

std::string export_done_text(std::string_view name, double seconds)
{
    return "EXPORTED " + std::string(name) + " (" + clock_text(seconds) + ")";
}

std::string export_failed_text(std::string_view reason)
{
    return "EXPORT FAILED: " + std::string(reason.empty() ? std::string_view("UNKNOWN") : reason);
}

// ---------------------------------------------------------------------------
// Layout

ExportPanelLayout layout_export_panel(int width) noexcept
{
    using namespace export_panel;
    ExportPanelLayout l;
    l.width = width;
    const int y1 = pad;
    const int y2 = y1 + line_h + pad;
    const int y3 = y2 + line_h + pad;
    const int y4 = y3 + line_h + pad;
    const int y5 = y4 + line_h + pad;
    const auto row = [&](int y, Rect& label, int label_width, int x) {
        label = Rect{x, y, label_width, line_h};
        return label.right() + gap;
    };
    const auto put = [&](int& x, int y, int w) {
        const Rect r{x, y, w, line_h};
        x = r.right() + gap;
        return r;
    };

    // Line 1: the range, the scene's bars, the length and size, CLOSE.
    int x = row(y1, l.range_label, label_w, pad);
    constexpr std::array<int, export_range_count> range_w{104, 136, 96, 104};
    for (std::size_t i = 0; i < export_range_count; ++i) {
        l.range[i] = put(x, y1, range_w[i]);
    }
    x += group_gap - gap;
    l.bars_minus = put(x, y1, step_button_w);
    l.bars = put(x, y1, bars_w);
    l.bars_plus = put(x, y1, step_button_w);
    l.close = Rect{width - pad - close_w, y1, close_w, line_h};
    x += group_gap - gap;
    l.info = Rect{x, y1, std::max(0, l.close.x - gap - x), line_h};

    // Line 2: the formats (issue #383: nine, a line of their own).
    x = row(y2, l.format_label, label_w, pad);
    for (std::size_t i = 0; i < export_format_count; ++i) {
        l.format[i] = put(x, y2, format_w);
    }

    // Line 3: the rate, STEMS, NORMALIZE.
    x = row(y3, l.rate_label, label_w, pad);
    constexpr std::array<int, export_rate_count> rate_w{80, 72, 72, 72};
    for (std::size_t i = 0; i < export_rate_count; ++i) {
        l.rate[i] = put(x, y3, rate_w[i]);
    }
    x += group_gap - gap;
    l.stems = put(x, y3, stems_w);
    l.normalize = put(x, y3, normalize_w);

    // Line 4: the tail; RENDER at the right of lines 4-5.
    l.render = Rect{width - pad - render_w, y4, render_w, 2 * line_h + pad};
    x = row(y4, l.tail_label, label_w, pad);
    constexpr std::array<int, export_tail_count> tail_w{80, 72, 72, 184};
    for (std::size_t i = 0; i < export_tail_count; ++i) {
        l.tail[i] = put(x, y4, tail_w[i]);
    }

    // Line 5: the folder, CHANGE, CANCEL (while it renders).
    x = row(y5, l.folder_label, label_w, pad);
    l.cancel = Rect{l.render.x - gap - cancel_w, y5, cancel_w, line_h};
    l.change = Rect{l.cancel.x - gap - change_w, y5, change_w, line_h};
    l.folder = Rect{x, y5, std::max(0, l.change.x - gap - x), line_h};
    return l;
}

} // namespace pun::ui
