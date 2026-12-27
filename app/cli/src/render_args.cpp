// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/cli/render_args.hpp>

#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <system_error>
#include <utility>

namespace pun::cli {

namespace {

using ui::ExportFormatChoice;
using ui::ExportRangeChoice;
using ui::ExportRateChoice;
using ui::ExportTailChoice;

std::string lower(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// A whole number from 1, digits only.
std::optional<std::size_t> positive(std::string_view s)
{
    if (s.empty() || s.size() > 9) {
        return std::nullopt;
    }
    std::size_t v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size() || v == 0) {
        return std::nullopt;
    }
    return v;
}

constexpr std::array<std::pair<std::string_view, ExportFormatChoice>, ui::export_format_count> formats{{
    {"wav16", ExportFormatChoice::wav16},
    {"wav24", ExportFormatChoice::wav24},
    {"wav32f", ExportFormatChoice::wav32f},
    {"flac16", ExportFormatChoice::flac16},
    {"flac24", ExportFormatChoice::flac24},
    {"mp3", ExportFormatChoice::mp3_320},
    {"opus128", ExportFormatChoice::opus128},
    {"opus192", ExportFormatChoice::opus192},
    {"opus256", ExportFormatChoice::opus256},
}};

constexpr std::array<std::pair<std::string_view, ExportRateChoice>, ui::export_rate_count> rates{{
    {"set", ExportRateChoice::set},
    {"44100", ExportRateChoice::r44100},
    {"48000", ExportRateChoice::r48000},
    {"96000", ExportRateChoice::r96000},
}};

constexpr std::array<std::pair<std::string_view, ExportTailChoice>, ui::export_tail_count> tails{{
    {"off", ExportTailChoice::off},
    {"2", ExportTailChoice::s2},
    {"4", ExportTailChoice::s4},
    {"silence", ExportTailChoice::until_silence},
}};

template <typename T, std::size_t N>
std::optional<T> pick(const std::array<std::pair<std::string_view, T>, N>& table, std::string_view value)
{
    const std::string v = lower(value);
    for (const auto& [name, choice] : table) {
        if (v == name) {
            return choice;
        }
    }
    return std::nullopt;
}

template <typename T, std::size_t N>
std::string names_of(const std::array<std::pair<std::string_view, T>, N>& table)
{
    std::string out;
    for (const auto& [name, choice] : table) {
        (void)choice;
        out += out.empty() ? "" : ", ";
        out += name;
    }
    return out;
}

std::optional<RangeArg> parse_range(std::string_view value)
{
    const std::string v = lower(value);
    if (v == "song") {
        return RangeArg{RangeKind::song, 0};
    }
    const auto colon = v.find(':');
    if (colon == std::string::npos) {
        return std::nullopt;
    }
    const std::string_view kind = std::string_view(v).substr(0, colon);
    const auto n = positive(std::string_view(v).substr(colon + 1));
    if (!n) {
        return std::nullopt;
    }
    if (kind == "from") {
        return RangeArg{RangeKind::from, *n};
    }
    if (kind == "step") {
        return RangeArg{RangeKind::step, *n};
    }
    if (kind == "scene") {
        return RangeArg{RangeKind::scene, *n};
    }
    return std::nullopt;
}

// A tempo in the set's range, decimals allowed: digits and one point only
// (no sign, exponent, inf or nan).
std::optional<double> parse_tempo(std::string_view s)
{
    if (s.empty() || s.size() > 16 ||
        !std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || c == '.'; })) {
        return std::nullopt;
    }
    // Read by hand: Apple's libc++ has no floating-point std::from_chars.
    // At most 16 characters, so the digits fit a 64-bit mantissa exactly.
    std::uint64_t mantissa = 0;
    int decimals = 0;
    int digits = 0;
    bool point = false;
    for (const char c : s) {
        if (c == '.') {
            if (point) {
                return std::nullopt; // a second point
            }
            point = true;
            continue;
        }
        mantissa = mantissa * 10u + static_cast<std::uint64_t>(c - '0');
        ++digits;
        if (point) {
            ++decimals;
        }
    }
    if (digits == 0) {
        return std::nullopt;
    }
    // One division by an exact power of ten (at most 10^15): correctly
    // rounded, the same double as from_chars would give.
    double scale = 1.0;
    for (int i = 0; i < decimals; ++i) {
        scale *= 10.0;
    }
    const double v = static_cast<double>(mantissa) / scale;
    if (!std::isfinite(v) || v < engine::set_tempo_min_bpm || v > engine::set_tempo_max_bpm) {
        return std::nullopt;
    }
    return v;
}

// "3,5": track numbers from 1; false on an empty part or a part that isn't one.
bool parse_tracks(std::string_view value, std::vector<std::size_t>& out)
{
    std::vector<std::size_t> got;
    std::size_t start = 0;
    while (true) {
        const auto comma = value.find(',', start);
        const auto n = positive(value.substr(start, comma == std::string_view::npos ? value.npos : comma - start));
        if (!n) {
            return false;
        }
        got.push_back(*n);
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    out.insert(out.end(), got.begin(), got.end());
    return true;
}

std::string two_digits(std::size_t n)
{
    char buf[24]; // room for any size_t: GCC's -Wformat-truncation counts it
    std::snprintf(buf, sizeof buf, "%02zu", n);
    return buf;
}

} // namespace

ParseResult parse_render_args(const std::vector<std::string>& arguments)
{
    ParseResult r;
    RenderArgs& a = r.args;
    const auto fail = [&r](std::string why) {
        r.error = std::move(why);
        return r;
    };
    bool options = true;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::string& arg = arguments[i];
        if (!options || arg.empty() || arg[0] != '-' || arg == "-") {
            a.sets.push_back(arg);
            continue;
        }
        if (arg == "--") {
            options = false;
            continue;
        }
        // --name=value, or --name value
        std::string name = arg;
        std::optional<std::string> inline_value;
        if (arg.rfind("--", 0) == 0) {
            const auto eq = arg.find('=');
            if (eq != std::string::npos) {
                name = arg.substr(0, eq);
                inline_value = arg.substr(eq + 1);
            }
        }
        const auto flag = [&]() -> bool {
            if (inline_value) {
                r.error = name + " takes no value";
                return false;
            }
            return true;
        };
        const auto value = [&]() -> std::optional<std::string> {
            if (inline_value) {
                return inline_value;
            }
            if (i + 1 >= arguments.size()) {
                r.error = name + " needs a value";
                return std::nullopt;
            }
            return arguments[++i];
        };

        static constexpr std::array<std::string_view, 11> render_only{
            "-o",     "--out",  "--out-dir", "--range",     "--bars",     "--format",
            "--rate", "--tail", "--stems",   "--normalize", "--overwrite"};
        if (std::find(render_only.begin(), render_only.end(), name) != render_only.end()) {
            a.render_only.push_back(name);
        }

        if (name == "-h" || name == "--help") {
            if (!flag()) {
                return r;
            }
            a.help = true;
        } else if (name == "--info") {
            if (!flag()) {
                return r;
            }
            a.info = true;
        } else if (name == "--version") {
            if (!flag()) {
                return r;
            }
            a.version = true;
        } else if (name == "-q" || name == "--quiet") {
            if (!flag()) {
                return r;
            }
            a.quiet = true;
        } else if (name == "--stems") {
            if (!flag()) {
                return r;
            }
            a.choices.stems = true;
        } else if (name == "--normalize") {
            if (!flag()) {
                return r;
            }
            a.choices.normalize = true;
        } else if (name == "--overwrite") {
            if (!flag()) {
                return r;
            }
            a.overwrite = true;
        } else if (name == "-o" || name == "--out") {
            const auto v = value();
            if (!v) {
                return r;
            }
            if (v->empty()) {
                return fail(name + " needs a file name");
            }
            a.out = *v;
        } else if (name == "--out-dir") {
            const auto v = value();
            if (!v) {
                return r;
            }
            if (v->empty()) {
                return fail("--out-dir needs a folder");
            }
            a.out_dir = *v;
        } else if (name == "--range") {
            const auto v = value();
            if (!v) {
                return r;
            }
            const auto range = parse_range(*v);
            if (!range) {
                return fail("--range " + *v + ": not song, from:<step>, step:<step> or scene:<scene> (from 1)");
            }
            a.range = *range;
        } else if (name == "--bars") {
            const auto v = value();
            if (!v) {
                return r;
            }
            const auto n = positive(*v);
            if (!n || *n > ui::export_max_bars) {
                return fail("--bars " + *v + ": not a number of bars from 1 to " +
                            std::to_string(ui::export_max_bars));
            }
            a.bars = static_cast<std::uint32_t>(*n);
        } else if (name == "--bpm") {
            const auto v = value();
            if (!v) {
                return r;
            }
            const auto bpm = parse_tempo(*v);
            if (!bpm) {
                return fail("--bpm " + *v + ": not a tempo from " + tempo_text(engine::set_tempo_min_bpm) + " to " +
                            tempo_text(engine::set_tempo_max_bpm));
            }
            a.bpm = *bpm;
        } else if (name == "--format") {
            const auto v = value();
            if (!v) {
                return r;
            }
            const auto f = pick(formats, *v);
            if (!f) {
                return fail("--format " + *v + ": not one of " + names_of(formats));
            }
            a.choices.format = *f;
        } else if (name == "--rate") {
            const auto v = value();
            if (!v) {
                return r;
            }
            const auto f = pick(rates, *v);
            if (!f) {
                return fail("--rate " + *v + ": not one of " + names_of(rates));
            }
            a.choices.rate = *f;
        } else if (name == "--tail") {
            const auto v = value();
            if (!v) {
                return r;
            }
            const auto f = pick(tails, *v);
            if (!f) {
                return fail("--tail " + *v + ": not one of " + names_of(tails));
            }
            a.choices.tail = *f;
        } else if (name == "--mute" || name == "--solo") {
            const auto v = value();
            if (!v) {
                return r;
            }
            if (!parse_tracks(*v, name == "--mute" ? a.mute : a.solo)) {
                return fail(name + " " + *v + ": not track numbers from 1, comma-separated (3,5)");
            }
        } else {
            return fail("unknown option " + name);
        }
    }

    if (a.help || a.version) {
        return r;
    }
    if (a.sets.empty()) {
        return fail("no set given");
    }
    if (a.info) {
        if (!a.render_only.empty()) {
            return fail("--info renders nothing: " + a.render_only.front() + " is a render's option");
        }
        return r; // one JSON line per set
    }
    if (a.sets.size() > 1 && !a.out.empty()) {
        return fail("-o names one file: with several sets (" + std::to_string(a.sets.size()) +
                    " given) use --out-dir");
    }
    if (!a.out.empty() && !a.out_dir.empty()) {
        return fail("-o and --out-dir together: give the folder in -o's path");
    }
    if (a.bars > 0 && (a.range.kind == RangeKind::song || a.range.kind == RangeKind::from ||
                       a.range.kind == RangeKind::step)) {
        return fail("--bars is a scene's length: use it with --range scene:<scene>");
    }
    return r;
}

std::string usage_text()
{
    return "punk-render: renders a pun.ktu.red/3 set to audio files, as EXPORT does.\n"
           "\n"
           "usage: punk-render [options] <set.punk3> [<set.punk3> ...]\n"
           "       punk-render --info [--bpm, --mute, --solo] <set.punk3> [...]\n"
           "\n"
           "Several sets are rendered one after another with the same options; a set\n"
           "that fails doesn't stop the others. A summary ends the run (stderr).\n"
           "\n"
           "  -o, --out <file>      the mix's file, one set only (default: <set>\n"
           "                        <yyyy-mm-dd hhmm>.<ext> in exports/ beside the set,\n"
           "                        as EXPORT)\n"
           "  --out-dir <folder>    the folder for every set's files (made if missing)\n"
           "  --range <range>       song | from:<step> | step:<step> | scene:<scene>,\n"
           "                        counted from 1 (default: song; scene:1 when the\n"
           "                        chain is empty)\n"
           "  --bars <n>            a scene's length in bars, 1-256 (default: the scene's)\n"
           "  --format <format>     wav16 | wav24 | wav32f | flac16 | flac24 | mp3 |\n"
           "                        opus128 | opus192 | opus256 (default: wav24)\n"
           "  --rate <rate>         set | 44100 | 48000 | 96000 (default: set, 48000)\n"
           "  --tail <tail>         off | 2 | 4 | silence (default: off)\n"
           "  --bpm <tempo>         the set at this tempo, 20-300, decimals allowed;\n"
           "                        the scenes' TEMPOs scaled with it (the default\n"
           "                        name gets <tempo> BPM before the date)\n"
           "  --stems               the stems too, in a folder named as the mix\n"
           "  --normalize           the master's peak to -0.3 dBFS (MP3, Opus: -1)\n"
           "  --mute <n,...>        mutes these tracks for this render (from 1, as\n"
           "                        the row numbers them; repeatable)\n"
           "  --solo <n,...>        solos these tracks for this render (repeatable);\n"
           "                        the solos first, then the mutes. The set's own\n"
           "                        MUTE and SOLO stay for the others; the set file\n"
           "                        is not changed\n"
           "  --overwrite           replace an existing file (default: numbered 2, 3...)\n"
           "  --info                renders nothing: prints each set as one line of\n"
           "                        JSON on stdout (file, version, tempo, time\n"
           "                        signature, rate, song length, tracks, scenes,\n"
           "                        chain, SPEECH texts not sung yet). Several sets\n"
           "                        allowed. --bpm, --mute and --solo are applied\n"
           "                        and shown; the render's options (-o, --out-dir,\n"
           "                        --range, --bars, --format, --rate, --tail,\n"
           "                        --stems, --normalize, --overwrite) are an error.\n"
           "                        Exit 0, or 2 if a set can't be read (the others\n"
           "                        are still printed)\n"
           "  -q, --quiet           no progress\n"
           "  -h, --help            this text\n"
           "  --version             the version\n"
           "\n"
           "stdout: each file written, one per line (the mix first, then the stems);\n"
           "with --info, one JSON object per set.\n"
           "stderr: progress, warnings and errors.\n"
           "exit: 0 done, 1 the render or a write failed, 2 bad arguments or a set\n"
           "that can't be read, 130 cancelled (Ctrl+C; nothing is left behind).\n"
           "With several sets, the worst one; Ctrl+C skips the sets not started.\n";
}

int worst_exit(int a, int b) noexcept
{
    const auto rank = [](int code) {
        switch (code) {
        case exit_done: return 0;
        case exit_failed: return 1;
        case exit_usage: return 2;
        case exit_cancelled: return 4;
        default: return 3; // anything else: worse than a usage error
        }
    };
    return rank(b) > rank(a) ? b : a;
}

std::string summary_text(std::size_t rendered, const std::vector<SetFailure>& failures, std::size_t not_rendered)
{
    std::string s = std::to_string(rendered) + " RENDERED";
    if (!failures.empty()) {
        s += ", " + std::to_string(failures.size()) + " FAILED: ";
        for (std::size_t i = 0; i < failures.size(); ++i) {
            s += (i == 0 ? "" : "; ") + failures[i].set + ": " + failures[i].reason;
        }
    }
    if (not_rendered > 0) {
        s += ", " + std::to_string(not_rendered) + " NOT RENDERED (CANCELLED)";
    }
    return s;
}

std::string version_text(std::string_view version)
{
    return "punk-render " + std::string(version);
}

std::string range_text(const RangeArg& range)
{
    switch (range.kind) {
    case RangeKind::unset: return {};
    case RangeKind::song: return "song";
    case RangeKind::from: return "from:" + std::to_string(range.number);
    case RangeKind::step: return "step:" + std::to_string(range.number);
    case RangeKind::scene: return "scene:" + std::to_string(range.number);
    }
    return {};
}

std::string_view format_name(ExportFormatChoice format) noexcept
{
    for (const auto& [name, choice] : formats) {
        if (choice == format) {
            return name;
        }
    }
    return "wav24";
}

ResolvedRange resolve_range(const RenderArgs& args, const engine::SetState& set)
{
    ResolvedRange r;
    const std::size_t steps = set.chain.steps.size();
    const std::size_t scenes = set.scenes.size();
    RangeKind kind = args.range.kind;
    std::size_t number = args.range.number;
    if (steps == 0 && (kind == RangeKind::unset || kind == RangeKind::song)) {
        // As EXPORT: with an empty chain only SCENE is offered.
        kind = RangeKind::scene;
        number = 1;
    } else if (kind == RangeKind::unset) {
        kind = RangeKind::song;
    }
    switch (kind) {
    case RangeKind::unset:
    case RangeKind::song: r.effective = ExportRangeChoice::song; break;
    case RangeKind::from:
    case RangeKind::step:
        if (steps == 0) {
            r.error = "the set's chain is empty: use --range scene:<scene>";
            return r;
        }
        if (number < 1 || number > steps) {
            r.error = "--range " + range_text(args.range) + ": the chain has " + std::to_string(steps) +
                      (steps == 1 ? " step" : " steps");
            return r;
        }
        r.effective = kind == RangeKind::from ? ExportRangeChoice::from_sel : ExportRangeChoice::step;
        r.step = number - 1;
        break;
    case RangeKind::scene:
        if (scenes == 0) {
            r.error = "nothing to render: the set has no scenes";
            return r;
        }
        if (number < 1 || number > scenes) {
            r.error = "--range scene:" + std::to_string(number) + ": the set has " + std::to_string(scenes) +
                      (scenes == 1 ? " scene" : " scenes");
            return r;
        }
        r.effective = ExportRangeChoice::scene;
        r.scene = set.scenes[number - 1].id;
        r.bars = args.bars;
        break;
    }
    if (args.bars > 0 && r.effective != ExportRangeChoice::scene) {
        r.error = "--bars is a scene's length: use it with --range scene:<scene>";
    }
    return r;
}

std::vector<std::size_t> row_tracks(const engine::SetState& set)
{
    std::vector<std::size_t> out;
    if (set.row.present) {
        for (const auto& r : set.row.tracks) {
            out.push_back(r.track);
        }
        return out;
    }
    const std::size_t n = std::max<std::size_t>({1, set.tracks.size(), set.channels.size()});
    for (std::size_t t = 0; t < n; ++t) {
        out.push_back(t);
    }
    return out;
}

std::optional<std::size_t> row_number(const std::vector<std::size_t>& row, std::size_t engine_track)
{
    const auto it = std::find(row.begin(), row.end(), engine_track);
    if (it == row.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(it - row.begin()) + 1;
}

std::string apply_mute_solo(const RenderArgs& args, engine::SetState& set)
{
    const std::vector<std::size_t> row = row_tracks(set);
    const std::size_t tracks = row.size();
    const auto engine_track = [&](std::size_t n) -> std::size_t { return row[n - 1]; };
    const std::array<std::pair<const std::vector<std::size_t>*, const char*>, 2> lists{
        {{&args.solo, "--solo"}, {&args.mute, "--mute"}}};
    std::size_t channels = set.channels.size();
    for (const auto& [list, name] : lists) {
        for (const std::size_t n : *list) {
            if (n < 1 || n > tracks || engine_track(n) >= engine::set_tracks_max) {
                return std::string(name) + " " + std::to_string(n) + ": the set has " + std::to_string(tracks) +
                       (tracks == 1 ? " track" : " tracks");
            }
            channels = std::max(channels, engine_track(n) + 1);
        }
    }
    // A capture leaves out the default channels at the end: one tapped gets its own.
    set.channels.resize(channels);
    // As the MUTE/SOLO button: SOLO is solo on, mute off; MUTE the other way.
    for (const std::size_t n : args.solo) {
        engine::SetChannel& c = set.channels[engine_track(n)];
        c.solo = true;
        c.mute = false;
    }
    for (const std::size_t n : args.mute) {
        engine::SetChannel& c = set.channels[engine_track(n)];
        c.mute = true;
        c.solo = false;
    }
    return {};
}

std::filesystem::path utf8_path(std::string_view s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::string path_utf8(const std::filesystem::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

OutputTarget output_target(const RenderArgs& args, const std::filesystem::path& default_folder,
                           std::string_view extension)
{
    OutputTarget t;
    if (args.out.empty()) {
        t.folder = args.out_dir.empty() ? default_folder : utf8_path(args.out_dir);
        return t;
    }
    const std::filesystem::path out = utf8_path(args.out);
    if (!out.has_filename()) {
        t.error = "-o " + args.out + ": not a file name";
        return t;
    }
    const std::string ext = path_utf8(out.extension());
    if (ext.empty()) {
        t.base_name = path_utf8(out.filename());
    } else if (lower(ext) == lower(extension)) {
        t.base_name = path_utf8(out.stem());
    } else {
        t.error = "-o " + args.out + ": the format's files end in " + std::string(extension) + ", not " + ext +
                  " (see --format)";
        return t;
    }
    t.folder = out.has_parent_path() ? out.parent_path() : std::filesystem::path(".");
    return t;
}

std::string tempo_text(double bpm)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.3f", bpm);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') {
        s.pop_back();
    }
    if (!s.empty() && s.back() == '.') {
        s.pop_back();
    }
    return s;
}

std::vector<std::string> apply_tempo(engine::SetState& set, double bpm)
{
    std::vector<std::string> warnings;
    const engine::SetTransport defaults;
    const double old = std::isfinite(set.transport.tempo_bpm)
                           ? std::clamp(set.transport.tempo_bpm, engine::set_tempo_min_bpm, engine::set_tempo_max_bpm)
                           : defaults.tempo_bpm;
    const double ratio = bpm / old;
    set.transport.tempo_bpm = bpm;
    for (std::size_t i = 0; i < set.scenes.size(); ++i) {
        engine::SceneContents& c = set.scenes[i].contents;
        if (!c.has_tempo()) {
            continue;
        }
        const double scaled = c.tempo_bpm * ratio;
        c.tempo_bpm = std::clamp(scaled, engine::SceneContents::min_tempo_bpm, engine::SceneContents::max_tempo_bpm);
        if (std::abs(c.tempo_bpm - scaled) > 1e-9) {
            warnings.push_back("SCENE " + std::to_string(i + 1) + " TEMPO " + tempo_text(scaled) +
                               " BPM: PLAYED AT " + tempo_text(c.tempo_bpm));
        }
    }
    return warnings;
}

std::vector<std::string> speech_warnings(const engine::SetState& set)
{
    std::vector<std::string> out;
    const auto unsung = [](const engine::SetSound& sound, const std::string& text) {
        if (engine::speech_text_id(text) == 0) {
            return false;
        }
        return std::none_of(sound.speech_renders.begin(), sound.speech_renders.end(),
                            [&](const engine::SpeechRender& r) { return r.text == text; });
    };
    const std::vector<std::size_t> row = row_tracks(set);
    for (std::size_t t = 0; t < set.tracks.size(); ++t) {
        const engine::SetTrack& track = set.tracks[t];
        const std::optional<std::size_t> number = row_number(row, t);
        const std::array<std::pair<const engine::SetSound*, char>, 2> sounds{{{&track.a, 'A'}, {&track.b, 'B'}}};
        for (const auto& [sound, letter] : sounds) {
            if (!sound->speech.on) {
                continue;
            }
            bool missing = unsung(*sound, sound->speech.text);
            for (const engine::SetScene& scene : set.scenes) {
                const engine::ClipId id = t < scene.contents.slots.size() ? scene.contents.slots[t] : engine::no_clip;
                if (missing || id == engine::no_clip) {
                    continue;
                }
                for (const engine::SetClip& c : set.clips) {
                    if (c.id == id && unsung(*sound, c.contents.text)) {
                        missing = true;
                    }
                }
            }
            if (missing) {
                out.push_back("SPEECH: T" + (number ? two_digits(*number) : std::string("--")) + " " + letter +
                              " HAS WORDS NOT SUNG YET: SILENT");
            }
        }
    }
    return out;
}

std::string progress_text(const ui::ExportRunProgress& p)
{
    switch (p.phase) {
    case ui::ExportJobPhase::idle: return {};
    case ui::ExportJobPhase::preparing:
        if (p.prepare_total == 0) {
            return "PREPARING";
        }
        return "PREPARING " + std::to_string(p.prepare_done) + "/" + std::to_string(p.prepare_total);
    case ui::ExportJobPhase::rendering:
    case ui::ExportJobPhase::writing:
    case ui::ExportJobPhase::finished: break;
    }
    return std::to_string(ui::export_percent(p)) + "%";
}

} // namespace pun::cli
