// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/sfz_import.hpp>

#include <pun/platform/sound_file.hpp>

#include <pun/engine/double_from_chars.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <system_error>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t max_text_bytes = 16u << 20; // an .sfz (or an #include) larger than this is refused
constexpr int max_include_depth = 8;

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lowered(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), lower);
    return out;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }
bool is_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

void add_note(SfzReport& report, std::string note)
{
    if (report.notes.size() < SfzReport::max_notes) {
        report.notes.push_back(std::move(note));
    } else if (report.notes.size() == SfzReport::max_notes) {
        report.notes.push_back("... more notes left out");
    }
}

// Shown in the report: printable ASCII, at most 40 characters.
std::string shown(std::string_view s)
{
    std::string out;
    for (const char c : s.substr(0, 40)) {
        out += (c >= 32 && c < 127) ? c : '?';
    }
    if (s.size() > 40) {
        out += "...";
    }
    return out;
}

std::optional<std::string> read_text(const fs::path& path)
{
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return std::nullopt;
    }
    const auto size = fs::file_size(path, ec);
    if (ec || size > max_text_bytes) {
        return std::nullopt;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return std::nullopt;
    }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3); // a UTF-8 BOM
    }
    return text;
}

// A path as UTF-8 text (never throws for a name the code page can't hold).
std::string utf8(const fs::path& p)
{
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// Text as a path: UTF-8, or (when it isn't valid UTF-8) Latin-1, as
// older .sfz files are written.
fs::path text_path(const std::string& p)
{
    try {
        return fs::path(std::u8string(p.begin(), p.end()));
    } catch (const std::system_error&) {
        std::u8string latin;
        for (const char ch : p) {
            const auto c = static_cast<unsigned char>(ch);
            if (c < 0x80) {
                latin += static_cast<char8_t>(c);
            } else {
                latin += static_cast<char8_t>(0xC0 | (c >> 6));
                latin += static_cast<char8_t>(0x80 | (c & 0x3F));
            }
        }
        return fs::path(latin);
    }
}

// A path written in an .sfz (/ or \ between folders) under `base`.
fs::path sfz_path(const fs::path& base, std::string_view written)
{
    std::string p(written);
    std::replace(p.begin(), p.end(), '\\', '/');
    const fs::path rel = text_path(p);
    return rel.is_absolute() ? rel : base / rel;
}

// ---- The parser ------------------------------------------------------------

using Opcodes = std::vector<std::pair<std::string, std::string>>;

enum class Header { none, control, global, master, group, region, other };

// The opcodes import_sfz maps; everything else is reported and skipped.
bool supported(std::string_view name)
{
    static constexpr std::array<std::string_view, 34> names{
        "sample",         "lokey",         "hikey",         "key",          "lovel",         "hivel",
        "pitch_keycenter", "tune",         "transpose",     "offset",       "end",           "loop_mode",
        "loopmode",       "loop_start",    "loopstart",     "loop_end",     "loopend",       "loop_crossfade",
        "volume",         "amplitude",     "pan",           "ampeg_attack", "ampeg_decay",   "ampeg_sustain",
        "ampeg_release",  "seq_length",    "seq_position",  "trigger",      "default_path",  "note_offset",
        "octave_offset",  "pitch",         "lochan",        "hichan"};
    // pitch is SFZ v1's tune; lochan / hichan are accepted (every channel plays).
    return std::find(names.begin(), names.end(), name) != names.end();
}

class Parser {
public:
    Parser(const fs::path& folder, SfzReport& report) : folder_(folder), report_(report) {}

    void run(std::string_view text, const std::string& label, int depth)
    {
        // Block comments out first (kept as spaces, newlines kept: the line
        // numbers stay right).
        std::string clean(text);
        for (std::size_t i = 0; i + 1 < clean.size(); ++i) {
            if (clean[i] == '/' && clean[i + 1] == '*') {
                const std::size_t close = clean.find("*/", i + 2);
                const std::size_t stop = close == std::string::npos ? clean.size() : close + 2;
                if (close == std::string::npos) {
                    add_note(report_, where(label, line_of(clean, i)) + ": a /* comment is never closed");
                }
                for (std::size_t k = i; k < stop; ++k) {
                    if (clean[k] != '\n') {
                        clean[k] = ' ';
                    }
                }
                i = stop - 1;
            }
        }
        int line = 0;
        std::size_t at = 0;
        while (at <= clean.size()) {
            const std::size_t nl = clean.find('\n', at);
            const std::size_t stop = nl == std::string::npos ? clean.size() : nl;
            ++line;
            do_line(std::string_view(clean).substr(at, stop - at), label, line, depth);
            if (nl == std::string::npos) {
                break;
            }
            at = nl + 1;
        }
    }

    std::vector<SfzRegion> finish()
    {
        flush_region();
        if (stray_ > 0) {
            add_note(report_, std::to_string(stray_) + " opcode(s) before any header ignored");
        }
        return std::move(regions_);
    }

private:
    static int line_of(const std::string& text, std::size_t pos)
    {
        return 1 + static_cast<int>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(pos), '\n'));
    }
    static std::string where(const std::string& label, int line)
    {
        return label.empty() ? "line " + std::to_string(line) : label + " line " + std::to_string(line);
    }

    std::string substitute(std::string_view line) const
    {
        std::string s(line);
        if (defines_.empty() || s.find('$') == std::string::npos) {
            return s;
        }
        // Longest names first, so $AB isn't read as $A then B.
        std::vector<const std::pair<const std::string, std::string>*> order;
        for (const auto& d : defines_) {
            order.push_back(&d);
        }
        std::sort(order.begin(), order.end(),
                  [](const auto* a, const auto* b) { return a->first.size() > b->first.size(); });
        std::string out;
        for (std::size_t i = 0; i < s.size();) {
            bool replaced = false;
            if (s[i] == '$') {
                for (const auto* d : order) {
                    if (s.compare(i, d->first.size(), d->first) == 0) {
                        if (out.size() + d->second.size() > max_text_bytes) {
                            return out; // runaway: stop growing
                        }
                        out += d->second;
                        i += d->first.size();
                        replaced = true;
                        break;
                    }
                }
            }
            if (!replaced) {
                out += s[i++];
            }
        }
        return out;
    }

    void do_line(std::string_view raw, const std::string& label, int line, int depth)
    {
        // A // comment: at the start or after a space.
        for (std::size_t i = 0; i + 1 < raw.size(); ++i) {
            if (raw[i] == '/' && raw[i + 1] == '/' && (i == 0 || is_space(raw[i - 1]))) {
                raw = raw.substr(0, i);
                break;
            }
        }
        const std::string_view t = trim(raw);
        if (t.empty()) {
            return;
        }
        if (t.front() == '#') {
            directive(t, label, line, depth);
            return;
        }
        const std::string text = substitute(t);
        std::string_view s(text);
        std::size_t i = 0;
        while (i < s.size()) {
            if (is_space(s[i])) {
                ++i;
                continue;
            }
            if (s[i] == '<') {
                const std::size_t close = s.find('>', i + 1);
                if (close == std::string_view::npos) {
                    add_note(report_, where(label, line) + ": header not closed: " + shown(s.substr(i)));
                    return;
                }
                header(lowered(trim(s.substr(i + 1, close - i - 1))), label, line);
                i = close + 1;
                continue;
            }
            std::size_t n = i;
            while (n < s.size() && is_name_char(s[n])) {
                ++n;
            }
            if (n == i || n >= s.size() || s[n] != '=') {
                std::size_t skip = i;
                while (skip < s.size() && !is_space(s[skip])) {
                    ++skip;
                }
                add_note(report_, where(label, line) + ": not an opcode, skipped: " + shown(s.substr(i, skip - i)));
                i = std::max(skip, i + 1);
                continue;
            }
            const std::string name = lowered(s.substr(i, n - i));
            // The value runs to the next " name=", a header or the line's end.
            std::size_t v = n + 1;
            std::size_t end = s.size();
            for (std::size_t k = v; k < s.size(); ++k) {
                if (s[k] == '<') {
                    end = k;
                    break;
                }
                if (is_space(s[k])) {
                    std::size_t a = k;
                    while (a < s.size() && is_space(s[a])) {
                        ++a;
                    }
                    std::size_t b = a;
                    while (b < s.size() && is_name_char(s[b])) {
                        ++b;
                    }
                    if (b > a && b < s.size() && s[b] == '=') {
                        end = k;
                        break;
                    }
                }
            }
            std::string_view value = trim(s.substr(v, end - v));
            if (supported(name) && name != "sample" && name != "default_path") {
                // A number or a word: what follows it is read again (as junk).
                std::size_t sp = 0;
                while (sp < value.size() && !is_space(value[sp])) {
                    ++sp;
                }
                if (sp < value.size()) {
                    end = static_cast<std::size_t>(value.data() + sp - s.data());
                    value = value.substr(0, sp);
                }
            }
            opcode(name, std::string(value));
            i = end;
        }
    }

    void directive(std::string_view t, const std::string& label, int line, int depth)
    {
        if (t.rfind("#define", 0) == 0) {
            std::string_view rest = trim(t.substr(7));
            std::size_t n = 0;
            while (n < rest.size() && !is_space(rest[n])) {
                ++n;
            }
            const std::string_view name = rest.substr(0, n);
            if (name.size() < 2 || name.front() != '$') {
                add_note(report_, where(label, line) + ": bad #define, skipped");
                return;
            }
            defines_[std::string(name)] = std::string(trim(rest.substr(n)));
            return;
        }
        if (t.rfind("#include", 0) == 0) {
            const std::string_view rest = trim(t.substr(8));
            const std::size_t q1 = rest.find('"');
            const std::size_t q2 = q1 == std::string_view::npos ? q1 : rest.find('"', q1 + 1);
            if (q2 == std::string_view::npos || q2 == q1 + 1) {
                add_note(report_, where(label, line) + ": bad #include, skipped");
                return;
            }
            const std::string file(rest.substr(q1 + 1, q2 - q1 - 1));
            if (folder_.empty()) {
                add_note(report_, where(label, line) + ": #include \"" + shown(file) + "\" not read");
                return;
            }
            if (depth >= max_include_depth) {
                add_note(report_, where(label, line) + ": #include \"" + shown(file) + "\" too deep, skipped");
                return;
            }
            const fs::path path = sfz_path(folder_, file);
            const std::string key = utf8(path.lexically_normal().generic_u8string());
            if (std::find(open_.begin(), open_.end(), key) != open_.end()) {
                add_note(report_, where(label, line) + ": #include \"" + shown(file) + "\" includes itself, skipped");
                return;
            }
            const auto text = read_text(path);
            if (!text) {
                add_note(report_, where(label, line) + ": #include \"" + shown(file) + "\" not found");
                return;
            }
            open_.push_back(key);
            run(*text, utf8(path.filename()), depth + 1);
            open_.pop_back();
            return;
        }
        add_note(report_, where(label, line) + ": unknown directive skipped: " + shown(t));
    }

    void header(const std::string& name, const std::string& label, int line)
    {
        flush_region();
        if (name == "control") {
            at_ = Header::control;
            control_.clear();
        } else if (name == "global") {
            at_ = Header::global;
            global_.clear();
            master_.clear();
            group_.clear();
            ++scope_;
        } else if (name == "master") {
            at_ = Header::master;
            master_.clear();
            group_.clear();
            ++scope_;
        } else if (name == "group") {
            at_ = Header::group;
            group_.clear();
            ++scope_;
        } else if (name == "region") {
            at_ = Header::region;
            region_open_ = true;
            region_.clear();
            region_where_ = where(label, line);
        } else {
            at_ = Header::other;
            ++skipped_headers_[name.empty() ? std::string("(empty)") : shown(name)];
        }
    }

    void opcode(const std::string& name, std::string value)
    {
        if (at_ == Header::other) {
            return; // counted with its header
        }
        if (at_ == Header::none) {
            ++stray_;
            return;
        }
        if (!supported(name) || ((name == "default_path" || name == "note_offset" || name == "octave_offset") !=
                                 (at_ == Header::control))) {
            ++skipped_opcodes_[shown(name)];
            return;
        }
        Opcodes* into = at_ == Header::control  ? &control_
                        : at_ == Header::global ? &global_
                        : at_ == Header::master ? &master_
                        : at_ == Header::group  ? &group_
                                                : &region_;
        into->emplace_back(name, std::move(value));
    }

    void flush_region()
    {
        if (!region_open_) {
            return;
        }
        region_open_ = false;
        SfzRegion r;
        r.where = region_where_;
        r.scope = scope_;
        for (const Opcodes* level : {&control_, &global_, &master_, &group_, &region_}) {
            r.opcodes.insert(r.opcodes.end(), level->begin(), level->end());
        }
        regions_.push_back(std::move(r));
        region_.clear();
    }

public:
    std::map<std::string, int> skipped_opcodes_;
    std::map<std::string, int> skipped_headers_;

private:
    fs::path folder_;
    SfzReport& report_;
    std::map<std::string, std::string> defines_;
    std::vector<std::string> open_; // the #include chain
    Header at_ = Header::none;
    Opcodes control_, global_, master_, group_, region_;
    bool region_open_ = false;
    std::string region_where_;
    std::uint32_t scope_ = 0;
    int stray_ = 0;
    std::vector<SfzRegion> regions_;
};

// ---- Values ----------------------------------------------------------------

std::optional<long long> as_int(std::string_view s)
{
    s = trim(s);
    if (!s.empty() && s.front() == '+') {
        s.remove_prefix(1);
    }
    long long v = 0;
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || p != s.data() + s.size() || s.empty()) {
        // SFZ files often write integers as 60.0.
        double d = 0.0;
        const auto [q, ec2] = pun::engine::double_from_chars(s.data(), s.data() + s.size(), d);
        if (ec2 != std::errc{} || q != s.data() + s.size() || s.empty() || !std::isfinite(d) ||
            std::abs(d) > 9.0e15) {
            return std::nullopt;
        }
        return static_cast<long long>(std::llround(d));
    }
    return v;
}

std::optional<double> as_double(std::string_view s)
{
    s = trim(s);
    if (!s.empty() && s.front() == '+') {
        s.remove_prefix(1);
    }
    double v = 0.0;
    const auto [p, ec] = pun::engine::double_from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || p != s.data() + s.size() || s.empty() || !std::isfinite(v)) {
        return std::nullopt;
    }
    return v;
}

// ---- Samples ---------------------------------------------------------------

struct Decoded {
    std::shared_ptr<const engine::Sample> sample; // nullptr: not usable (error set)
    std::string error;
    double ratio = 1.0;        // converted frames per file frame
    std::int64_t file_frames = 0;
    bool has_loop = false;     // the file's first loop (WAV smpl)
    std::int64_t loop_start = 0;
    std::int64_t loop_end = 0; // inclusive, as the file holds it
    int unity_note = -1;       // the file's root (WAV smpl), -1: none
};

// The sample through load_sample_file (WAV, AIFF, FLAC, Ogg; its checks and
// rate conversion), plus a WAV's smpl loop and unity note from its header.
Decoded decode_sample(juce::AudioFormatManager& formats, const fs::path& path, double engine_rate)
{
    Decoded out;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        out.error = "missing";
        return out;
    }
    const LoadedSound loaded = load_sample_file(path, engine_rate);
    if (!loaded.ok || loaded.sound == nullptr || loaded.original == nullptr) {
        out.error = loaded.error.empty() ? std::string("not readable") : loaded.error;
        return out;
    }
    const std::int64_t frames = loaded.original->frames();
    const juce::File file(path.wstring().c_str());
    if (std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file)); reader != nullptr) {
        const juce::StringPairArray& meta = reader->metadataValues;
        if (meta.getValue("NumSampleLoops", "0").getIntValue() > 0) {
            const auto ls = meta.getValue("Loop0Start", "-1").getLargeIntValue();
            const auto le = meta.getValue("Loop0End", "-1").getLargeIntValue();
            if (ls >= 0 && le > ls && le < frames) {
                out.has_loop = true;
                out.loop_start = ls;
                out.loop_end = le;
            }
        }
        if (meta.containsKey("MidiUnityNote")) {
            const int u = meta.getValue("MidiUnityNote", "-1").getIntValue();
            out.unity_note = u >= 0 && u <= 127 ? u : -1;
        }
    }
    out.sample = loaded.sound;
    out.file_frames = frames;
    out.ratio = static_cast<double>(out.sample->frames()) / static_cast<double>(frames);
    return out;
}

// ---- Regions into zones ----------------------------------------------------

struct Candidate {
    std::size_t region = 0;
    std::string where;
    std::string sample; // as written, default_path included
    int lo = 0, hi = 127, vlo = 1, vhi = 127, centre = 60;
    bool centre_from_file = false;
    long long tune = 0, transpose = 0;
    long long offset = 0, end = -2; // -2: unset
    std::string loop_mode;          // empty: unset
    long long loop_start = -1, loop_end = -1;
    double loop_xfade = 0.0;
    double volume = 0.0;
    double pan = 0.0;
    std::array<double, 4> env{0.0, 0.0, 100.0, 0.001}; // attack, decay, sustain %, release
    bool env_given = false;
    long long seq_length = 1, seq_position = 1;
    std::uint32_t scope = 0;
    std::uint32_t group = 0;
};

std::string seconds_text(double s)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", s);
    return buf;
}

// The region's opcodes read in order (a later one wins); a reason when
// the region is dropped.
std::optional<std::string> read_region(const SfzRegion& r, Candidate& c, SfzReport& report)
{
    std::string default_path;
    long long note_offset = 0, octave_offset = 0;
    std::optional<std::string> trigger;
    bool no_keys = false;
    bool have_sample = false;
    std::string sample;
    const auto bad = [&](const std::string& name, const std::string& value) {
        add_note(report, "region " + std::to_string(c.region + 1) + " (" + r.where + "): bad value " + name + "=" +
                             shown(value) + ", ignored");
    };
    const auto note_of = [&](const std::string& name, const std::string& value, int& into) {
        const std::string_view v = trim(value);
        if (v == "-1") {
            if (name == "hikey" || name == "key") {
                no_keys = true;
            } else if (name == "lokey") {
                into = 0;
            }
            return;
        }
        const int n = sfz_note(v);
        if (n < 0) {
            bad(name, value);
        } else {
            into = n;
        }
    };
    for (const auto& [name, value] : r.opcodes) {
        if (name == "default_path") {
            default_path = value;
        } else if (name == "note_offset" || name == "octave_offset") {
            if (const auto v = as_int(value); v && std::abs(*v) <= 127) {
                (name == "note_offset" ? note_offset : octave_offset) = *v;
            } else {
                bad(name, value);
            }
        } else if (name == "sample") {
            sample = value;
            have_sample = !value.empty();
            c.sample = default_path + value;
        } else if (name == "lokey") {
            note_of(name, value, c.lo);
        } else if (name == "hikey") {
            note_of(name, value, c.hi);
        } else if (name == "key") {
            int k = -1;
            note_of(name, value, k);
            if (k >= 0) {
                c.lo = c.hi = c.centre = k;
                c.centre_from_file = false;
            }
        } else if (name == "pitch_keycenter") {
            if (lowered(trim(value)) == "sample") {
                c.centre_from_file = true;
            } else {
                int k = c.centre;
                note_of(name, value, k);
                c.centre = k;
                c.centre_from_file = false;
            }
        } else if (name == "lovel" || name == "hivel") {
            const auto v = as_int(value);
            if (!v || *v < 0 || *v > 127) {
                bad(name, value);
            } else {
                (name == "lovel" ? c.vlo : c.vhi) = static_cast<int>(*v);
            }
        } else if (name == "tune" || name == "pitch" || name == "transpose") {
            const auto v = as_int(value);
            if (!v || std::abs(*v) > 9600) {
                bad(name, value);
            } else {
                (name == "transpose" ? c.transpose : c.tune) = *v;
            }
        } else if (name == "offset" || name == "end" || name == "loop_start" || name == "loopstart" ||
                   name == "loop_end" || name == "loopend") {
            const auto v = as_int(value);
            if (!v || *v < -1 || *v > (1ll << 40)) {
                bad(name, value);
            } else if (name == "offset") {
                c.offset = std::max(0ll, *v);
            } else if (name == "end") {
                c.end = *v;
            } else if (name == "loop_start" || name == "loopstart") {
                c.loop_start = *v;
            } else {
                c.loop_end = *v;
            }
        } else if (name == "loop_mode" || name == "loopmode") {
            const std::string m = lowered(trim(value));
            if (m == "no_loop" || m == "one_shot" || m == "loop_continuous" || m == "loop_sustain") {
                c.loop_mode = m;
            } else {
                bad(name, value);
            }
        } else if (name == "loop_crossfade") {
            const auto v = as_double(value);
            if (!v || *v < 0.0) {
                bad(name, value);
            } else {
                c.loop_xfade = *v;
            }
        } else if (name == "volume") {
            if (const auto v = as_double(value)) {
                c.volume = *v;
            } else {
                bad(name, value);
            }
        } else if (name == "amplitude") {
            const auto v = as_double(value);
            if (!v || *v < 0.0) {
                bad(name, value);
            } else {
                c.volume = *v <= 0.0 ? engine::KeymapZone::min_gain_db : 20.0 * std::log10(*v / 100.0);
            }
        } else if (name == "pan") {
            if (const auto v = as_double(value)) {
                c.pan = std::clamp(*v, -100.0, 100.0);
            } else {
                bad(name, value);
            }
        } else if (name.rfind("ampeg_", 0) == 0) {
            const auto v = as_double(value);
            const int k = name == "ampeg_attack" ? 0 : name == "ampeg_decay" ? 1 : name == "ampeg_sustain" ? 2 : 3;
            if (!v || *v < 0.0) {
                bad(name, value);
            } else {
                c.env[static_cast<std::size_t>(k)] = k == 2 ? std::min(*v, 100.0) : *v;
                c.env_given = true;
            }
        } else if (name == "seq_length" || name == "seq_position") {
            const auto v = as_int(value);
            if (!v || *v < 1 || *v > 100) {
                bad(name, value);
            } else {
                (name == "seq_length" ? c.seq_length : c.seq_position) = *v;
            }
        } else if (name == "trigger") {
            trigger = lowered(trim(value));
        }
        // lochan / hichan: every channel plays.
    }
    if (trigger && *trigger != "attack") {
        return "trigger=" + shown(*trigger);
    }
    if (!have_sample) {
        return std::string("no sample");
    }
    if (!sample.empty() && sample.front() == '*') {
        return "a generated sample (" + shown(sample) + ")";
    }
    if (no_keys) {
        return std::string("not played by keys (key -1)");
    }
    if (c.end == 0 || c.end == -1) {
        return "silent (end=" + std::to_string(c.end) + ")";
    }
    const long long shift = note_offset + 12 * octave_offset; // a played note n sounds as n + shift
    if (c.lo > c.hi) {
        std::swap(c.lo, c.hi);
    }
    const long long lo = c.lo - shift, hi = c.hi - shift;
    if (hi < 0 || lo > 127) {
        return std::string("its keys are off the keyboard (note_offset)");
    }
    c.lo = static_cast<int>(std::clamp(lo, 0ll, 127ll));
    c.hi = static_cast<int>(std::clamp(hi, 0ll, 127ll));
    c.centre = static_cast<int>(std::clamp(static_cast<long long>(c.centre) - shift, -127ll, 254ll));
    c.vlo = std::max(c.vlo, 1);
    c.vhi = std::max(c.vhi, 1);
    if (c.vlo > c.vhi) {
        std::swap(c.vlo, c.vhi);
    }
    c.scope = r.scope;
    return std::nullopt;
}

struct Stage {
    double value;
    int count;
};

// The value the regions share or the most common one (ties: the first).
double agreed(const std::vector<double>& values, const char* name, bool percent, SfzReport& report)
{
    std::vector<Stage> seen;
    for (const double v : values) {
        auto it = std::find_if(seen.begin(), seen.end(), [&](const Stage& s) { return s.value == v; });
        if (it == seen.end()) {
            seen.push_back({v, 1});
        } else {
            ++it->count;
        }
    }
    if (seen.empty()) {
        return 0.0;
    }
    const auto best = std::max_element(seen.begin(), seen.end(),
                                       [](const Stage& a, const Stage& b) { return a.count < b.count; });
    if (seen.size() > 1) {
        const char* unit = percent ? " %" : " s";
        std::string text = std::string(name) + " differs between regions (";
        for (std::size_t k = 0; k < seen.size() && k < 4; ++k) {
            text += (k > 0 ? ", " : "") + seconds_text(seen[k].value) + unit + " in " + std::to_string(seen[k].count);
        }
        text += seen.size() > 4 ? ", ...)" : ")";
        text += ": " + seconds_text(best->value) + unit + " used for the sound";
        add_note(report, text);
    }
    return best->value;
}

} // namespace

const std::string* SfzRegion::find(std::string_view name) const noexcept
{
    for (auto it = opcodes.rbegin(); it != opcodes.rend(); ++it) {
        if (it->first == name) {
            return &it->second;
        }
    }
    return nullptr;
}

int sfz_note(std::string_view value) noexcept
{
    const std::string_view v = trim(value);
    if (v.empty()) {
        return -1;
    }
    if ((v.front() >= '0' && v.front() <= '9') || v.front() == '-' || v.front() == '+') {
        long long n = 0;
        std::string_view digits = v.front() == '+' ? v.substr(1) : v;
        const auto [p, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
        if (ec != std::errc{} || p != digits.data() + digits.size()) {
            double d = 0.0; // 60.0
            const auto [q, ec2] = pun::engine::double_from_chars(digits.data(), digits.data() + digits.size(), d);
            if (ec2 != std::errc{} || q != digits.data() + digits.size() || d != std::floor(d)) {
                return -1;
            }
            n = static_cast<long long>(d);
        }
        return n >= 0 && n <= 127 ? static_cast<int>(n) : -1;
    }
    static constexpr std::array<int, 7> semis{9, 11, 0, 2, 4, 5, 7}; // a b c d e f g
    const char letter = lower(v.front());
    if (letter < 'a' || letter > 'g') {
        return -1;
    }
    int note = semis[static_cast<std::size_t>(letter - 'a')];
    std::size_t i = 1;
    if (i < v.size() && v[i] == '#') {
        ++note;
        ++i;
    } else if (i < v.size() && (v[i] == 'b' || v[i] == 'B') && i + 1 < v.size()) {
        --note;
        ++i;
    }
    const std::string_view oct = v.substr(i);
    int octave = 0;
    const auto [p, ec] = std::from_chars(oct.data(), oct.data() + oct.size(), octave);
    if (oct.empty() || ec != std::errc{} || p != oct.data() + oct.size() || octave < -1 || octave > 9) {
        return -1;
    }
    const int n = (octave + 1) * 12 + note; // c4 = 60, c-1 = 0
    return n >= 0 && n <= 127 ? n : -1;
}

bool is_sfz_file(const fs::path& path) { return lowered(utf8(path.extension())) == ".sfz"; }

std::vector<SfzRegion> parse_sfz(std::string_view text, const fs::path& folder, SfzReport& report)
{
    Parser p(folder, report);
    p.run(text, {}, 0);
    std::vector<SfzRegion> regions = p.finish();
    for (const auto& [name, count] : p.skipped_opcodes_) {
        report.skipped_opcodes.emplace_back(name, count);
    }
    for (const auto& [name, count] : p.skipped_headers_) {
        report.skipped_headers.emplace_back(name, count);
    }
    return regions;
}

std::vector<std::string> SfzReport::lines() const
{
    std::vector<std::string> out;
    for (const auto& [name, count] : skipped_opcodes) {
        out.push_back("SKIPPED OPCODE: " + name + " (" + std::to_string(count) + ")");
    }
    for (const auto& [name, count] : skipped_headers) {
        out.push_back("SKIPPED HEADER: <" + name + "> (" + std::to_string(count) + ")");
    }
    for (const std::string& s : missing_samples) {
        out.push_back("SAMPLE MISSING: " + s);
    }
    for (const std::string& s : dropped_regions) {
        out.push_back("DROPPED " + s);
    }
    out.insert(out.end(), notes.begin(), notes.end());
    return out;
}

ImportResult import_sfz(const fs::path& path, double engine_rate)
{
    ImportResult out;
    SfzReport rep;
    out.path = path;
    out.name = utf8(path.stem());
    const std::string file_name = utf8(path.filename());
    try {
        const auto text = read_text(path);
        if (!text) {
            std::error_code ec;
            out.error = (fs::is_regular_file(path, ec) ? "CANNOT READ: " : "FILE MISSING: ") + file_name;
            return out;
        }
        const fs::path folder = path.parent_path();
        const std::vector<SfzRegion> regions = parse_sfz(*text, folder.empty() ? fs::path(".") : folder, rep);

        // Regions into candidates.
        std::vector<Candidate> cands;
        for (std::size_t k = 0; k < regions.size(); ++k) {
            Candidate c;
            c.region = k;
            c.where = regions[k].where;
            if (const auto why = read_region(regions[k], c, rep)) {
                rep.dropped_regions.push_back("region " + std::to_string(k + 1) + " (" + c.where +
                                                     "): " + *why);
                continue;
            }
            cands.push_back(std::move(c));
        }

        // Round robin: one group per scope with seq_length > 1, zones in
        // sequence order within it.
        std::map<std::uint32_t, std::uint32_t> groups;
        for (Candidate& c : cands) {
            if (c.seq_length > 1) {
                auto [it, fresh] = groups.emplace(c.scope, static_cast<std::uint32_t>(groups.size() + 1));
                c.group = it->second;
                (void)fresh;
            }
        }
        std::stable_sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
            if (a.group != b.group) {
                return a.group < b.group;
            }
            return a.group != 0 && a.seq_position < b.seq_position;
        });
        if (cands.size() > engine::Keymap::max_zones) {
            for (std::size_t k = engine::Keymap::max_zones; k < cands.size(); ++k) {
                rep.dropped_regions.push_back("region " + std::to_string(cands[k].region + 1) + " (" +
                                                     cands[k].where + "): over " +
                                                     std::to_string(engine::Keymap::max_zones) + " zones");
            }
            cands.resize(engine::Keymap::max_zones);
        }

        // Samples, each file once.
        juce::AudioFormatManager formats;
        formats.registerBasicFormats(); // WAV, AIFF, FLAC, Ogg Vorbis (and MP3 where the OS offers it)
        std::map<std::string, Decoded> decoded;
        std::set<std::string> missing;
        std::vector<double> env[4];
        bool sustain_noted = false, one_shot_noted = false, amp_given = false;
        for (const Candidate& c : cands) {
            const fs::path file = sfz_path(folder, c.sample).lexically_normal();
            const std::string key = lowered(utf8(file.generic_u8string()));
            auto it = decoded.find(key);
            if (it == decoded.end()) {
                it = decoded.emplace(key, decode_sample(formats, file, engine_rate)).first;
                if (it->second.sample != nullptr) {
                    ++out.samples;
                    out.audio_bytes += static_cast<std::uint64_t>(it->second.sample->frames()) *
                                       it->second.sample->channel_count() * sizeof(float);
                }
            }
            const Decoded& d = it->second;
            const std::string label = "region " + std::to_string(c.region + 1) + " (" + c.where + "): ";
            if (d.sample == nullptr) {
                if (d.error == "missing") {
                    if (missing.insert(c.sample).second) {
                        rep.missing_samples.push_back(c.sample);
                    }
                    rep.dropped_regions.push_back(label + "sample missing: " + shown(c.sample));
                } else {
                    rep.dropped_regions.push_back(label + "sample " + shown(c.sample) + ": " + d.error);
                }
                continue;
            }
            const auto at = [&](long long f) {
                return static_cast<std::int64_t>(std::llround(static_cast<double>(f) * d.ratio));
            };
            engine::KeymapZone z;
            z.sample = d.sample;
            z.key_lo = static_cast<std::uint8_t>(c.lo);
            z.key_hi = static_cast<std::uint8_t>(c.hi);
            z.vel_lo = static_cast<std::uint8_t>(c.vlo);
            z.vel_hi = static_cast<std::uint8_t>(c.vhi);
            const int centre = c.centre_from_file ? (d.unity_note >= 0 ? d.unity_note : 60) : c.centre;
            // The region sounds `cents` higher: its root is that much lower.
            const long long cents = c.transpose * 100 + c.tune;
            const long long semis = (cents >= 0 ? cents + 50 : cents - 50) / 100;
            long long root = centre - semis;
            z.fine_tune_cents = static_cast<double>(cents - semis * 100);
            if (root < 0 || root > 127) {
                add_note(rep, label + "its pitch is off the keyboard, root clamped");
                root = std::clamp(root, 0ll, 127ll);
            }
            z.root_key = static_cast<std::uint8_t>(root);
            if (c.offset >= d.file_frames) {
                rep.dropped_regions.push_back(label + "offset past the sample's end");
                continue;
            }
            z.start = at(c.offset);
            z.end = c.end > 0 ? std::min(at(c.end + 1), d.sample->frames()) : -1;
            // The loop.
            bool loop_on = false;
            if (c.loop_mode.empty()) {
                loop_on = d.has_loop; // SFZ: unset loops only where the file has one
            } else {
                loop_on = c.loop_mode == "loop_continuous" || c.loop_mode == "loop_sustain";
                if (c.loop_mode == "loop_sustain" && !sustain_noted) {
                    sustain_noted = true;
                    add_note(rep, "loop_sustain plays as loop_continuous (the loop runs through the release)");
                }
                if (c.loop_mode == "one_shot" && !one_shot_noted) {
                    one_shot_noted = true;
                    add_note(rep, "one_shot plays as no_loop (a note off releases it)");
                }
            }
            if (loop_on) {
                const long long ls = c.loop_start >= 0 ? c.loop_start : d.has_loop ? d.loop_start : 0;
                const long long le = c.loop_end > 0 ? c.loop_end : d.has_loop ? d.loop_end : -1;
                z.loop.on = true;
                z.loop.start = at(ls);
                z.loop.end = le >= 0 ? at(le + 1) : -1;
                z.loop.crossfade_ms = std::min(c.loop_xfade * 1000.0, engine::ZoneLoop::max_crossfade_ms);
            }
            if (c.volume < engine::KeymapZone::min_gain_db || c.volume > engine::KeymapZone::max_gain_db) {
                add_note(rep, label + "volume " + seconds_text(c.volume) + " dB clamped");
            }
            z.gain_db = std::clamp(c.volume, engine::KeymapZone::min_gain_db, engine::KeymapZone::max_gain_db);
            z.pan = c.pan / 100.0;
            z.group = c.group;
            out.zones.push_back(std::move(z));
            for (std::size_t k = 0; k < 4; ++k) {
                env[k].push_back(c.env[k]);
            }
            amp_given = amp_given || c.env_given;
        }

        if (out.zones.empty()) {
            out.error = "NO PLAYABLE REGIONS: " + file_name;
            out.report = rep.lines();
            return out;
        }
        if (amp_given) {
            const double max_s = engine::AmpEnvelopeSettings::max_seconds;
            engine::AmpEnvelopeSettings amp;
            amp.attack_seconds = std::min(agreed(env[0], "ampeg_attack", false, rep), max_s);
            amp.decay_seconds = std::min(agreed(env[1], "ampeg_decay", false, rep), max_s);
            amp.sustain_level =
                static_cast<float>(std::clamp(agreed(env[2], "ampeg_sustain", true, rep) / 100.0, 0.0, 1.0));
            amp.release_seconds = std::min(agreed(env[3], "ampeg_release", false, rep), max_s);
            out.envelope = amp;
        }
        out.report = rep.lines();
        out.ok = true;
    } catch (const std::exception& e) {
        out = ImportResult{};
        out.path = path;
        out.name = utf8(path.stem());
        out.error = "IMPORT FAILED: " + file_name + ": " + e.what();
    } catch (...) {
        out = ImportResult{};
        out.path = path;
        out.name = utf8(path.stem());
        out.error = "IMPORT FAILED: " + file_name;
    }
    return out;
}

} // namespace pun::platform
