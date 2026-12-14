// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/clip_library.hpp>

#include <pun/platform/app_folders.hpp>

#include "take_files.hpp"

#include <pun/engine/engine.hpp>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* clip_format = "pun.ktu.red.3 clip";
constexpr int clip_version = 2;       // 2 (ADR 0323): "beats"; 1 had "bars" of 4/4, still read
constexpr const char* index_format = "pun.ktu.red.3 recent clips";
constexpr int index_version = 2;      // 2: rows with "beats"; a version 1 index is rebuilt

double ms_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

bool ends_with(const std::string& s, const char* tail)
{
    const std::size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

bool is_clip_file_name(const std::string& name)
{
    return name.rfind("clip-", 0) == 0 && ends_with(name, ".json") && name.find_first_of("/\\:") == std::string::npos;
}

std::string quoted(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out += ' ';
        } else {
            out += c;
        }
    }
    return out + "\"";
}

// A TEXT (issue #350), exactly: its lines too (a space for a line break would
// make it another text, with no speech rendered).
std::string quoted_text(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (u < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(u));
            out += buf;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

std::string hex64(std::uint64_t v)
{
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

std::optional<std::uint64_t> parse_hex64(const std::string& s)
{
    if (s.empty() || s.size() > 16) {
        return std::nullopt;
    }
    std::uint64_t v = 0;
    for (const char c : s) {
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= static_cast<std::uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= static_cast<std::uint64_t>(c - 'a' + 10);
        } else {
            return std::nullopt;
        }
    }
    return v;
}

const char* step_name(engine::StepLength step)
{
    switch (step) {
    case engine::StepLength::sixteenth: return "1/16";
    case engine::StepLength::eighth: return "1/8";
    case engine::StepLength::thirty_second: return "1/32";
    case engine::StepLength::eighth_triplet: return "1/8T";
    case engine::StepLength::sixteenth_triplet: return "1/16T";
    case engine::StepLength::thirty_second_triplet: return "1/32T";
    case engine::StepLength::quarter: return "1/4";
    case engine::StepLength::half: return "1/2";
    case engine::StepLength::bar: return "1 BAR";
    }
    return "1/16";
}

std::optional<engine::StepLength> step_of(const juce::String& s)
{
    for (const auto step : {engine::StepLength::sixteenth, engine::StepLength::eighth, engine::StepLength::thirty_second,
                            engine::StepLength::eighth_triplet, engine::StepLength::sixteenth_triplet,
                            engine::StepLength::thirty_second_triplet, engine::StepLength::quarter,
                            engine::StepLength::half, engine::StepLength::bar}) {
        if (s == step_name(step)) {
            return step;
        }
    }
    return std::nullopt;
}

const char* quantize_name(engine::LaunchQuantize q)
{
    switch (q) {
    case engine::LaunchQuantize::project: return "project";
    case engine::LaunchQuantize::bar: return "bar";
    case engine::LaunchQuantize::beat: return "beat";
    case engine::LaunchQuantize::immediate: return "now";
    }
    return "project";
}

std::optional<engine::LaunchQuantize> quantize_of(const juce::String& s)
{
    for (const auto q : {engine::LaunchQuantize::project, engine::LaunchQuantize::bar, engine::LaunchQuantize::beat,
                         engine::LaunchQuantize::immediate}) {
        if (s == quantize_name(q)) {
            return q;
        }
    }
    return std::nullopt;
}

bool is_integer(const juce::var& v) { return v.isInt() || v.isInt64(); }

std::optional<std::int64_t> integer(const juce::var& v, std::int64_t lo, std::int64_t hi)
{
    if (!is_integer(v)) {
        return std::nullopt;
    }
    const auto x = static_cast<std::int64_t>(static_cast<juce::int64>(v));
    if (x < lo || x > hi) {
        return std::nullopt;
    }
    return x;
}

// The contents' canonical JSON lines (what the hash covers), each ending
// ",\n" except the last, which ends "\n".
std::string contents_lines(const engine::ClipContents& c)
{
    std::string out;
    out.reserve(64 + c.notes.size() * 28);
    out += "\"name\": " + quoted(c.name) + ",\n";
    out += "\"beats\": " + std::to_string(c.beats) + ",\n";
    out += "\"step\": " + quoted(step_name(c.step)) + ",\n";
    out += "\"quantize\": " + quoted(quantize_name(c.quantize)) + ",\n";
    if (!c.text.empty()) { // issue #350: absent = none, so older kept clips keep their hash
        out += "\"text\": " + quoted_text(c.text) + ",\n";
    }
    out += "\"rows\": [";
    for (std::size_t i = 0; i < c.rows.size(); ++i) {
        out += (i > 0 ? ", " : "") + std::to_string(c.rows[i]);
    }
    out += "],\n\"notes\": [";
    for (std::size_t i = 0; i < c.notes.size(); ++i) {
        const engine::ClipNote& n = c.notes[i];
        out += i > 0 ? ",\n  [" : "\n  [";
        out += std::to_string(n.pitch) + ", " + std::to_string(n.start) + ", " + std::to_string(n.length) + ", " +
               std::to_string(n.velocity) + ", " + (n.accent ? "1" : "0") + "]";
    }
    out += c.notes.empty() ? "]\n" : "\n]\n";
    return out;
}

std::uint64_t fnv1a(const std::string& s)
{
    std::uint64_t h = 14695981039346656037ull;
    for (const char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

struct UtcTime {
    std::string iso;  // 2026-11-23T14:25:01.123Z
    std::string name; // 20261123-142501-123
    std::int64_t unix_ms = 0;
};

UtcTime utc(std::chrono::system_clock::time_point tp)
{
    using namespace std::chrono;
    const auto ms = floor<milliseconds>(tp);
    const auto day = floor<days>(ms);
    const year_month_day ymd{day};
    const hh_mm_ss hms{ms - day};
    char iso[40];
    char name[40];
    const int y = static_cast<int>(ymd.year());
    const unsigned mo = static_cast<unsigned>(ymd.month());
    const unsigned d = static_cast<unsigned>(ymd.day());
    const auto h = static_cast<unsigned>(hms.hours().count());
    const auto mi = static_cast<unsigned>(hms.minutes().count());
    const auto s = static_cast<unsigned>(hms.seconds().count());
    const auto sub = static_cast<unsigned>(hms.subseconds().count());
    std::snprintf(iso, sizeof iso, "%04d-%02u-%02uT%02u:%02u:%02u.%03uZ", y, mo, d, h, mi, s, sub);
    std::snprintf(name, sizeof name, "%04d%02u%02u-%02u%02u%02u-%03u", y, mo, d, h, mi, s, sub);
    return {iso, name, static_cast<std::int64_t>(ms.time_since_epoch().count())};
}

std::optional<std::string> read_file(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0) {
        return std::nullopt;
    }
    file.seekg(0, std::ios::beg);
    std::string text(static_cast<std::size_t>(size), '\0');
    file.read(text.data(), static_cast<std::streamsize>(size));
    if (file.gcount() != static_cast<std::streamsize>(size)) {
        return std::nullopt;
    }
    return text;
}

juce::var parse_json(const std::string& text)
{
    juce::var v;
    if (juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())), v).failed()) {
        return {};
    }
    return v;
}

std::int64_t write_time(const fs::path& path)
{
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    return ec ? 0 : static_cast<std::int64_t>(t.time_since_epoch().count());
}

RecentClip make_row(const fs::path& file, std::int64_t file_time, const ClipFile& f)
{
    RecentClip r;
    r.name = f.contents.name;
    r.file = file;
    r.file_time = file_time;
    r.beats = f.contents.beats;
    r.notes = static_cast<std::uint32_t>(f.contents.notes.size());
    r.kept_at = f.kept_at;
    r.kept_at_unix_ms = f.kept_at_unix_ms;
    r.hash = f.hash;
    return r;
}

bool newer(const RecentClip& a, const RecentClip& b)
{
    if (a.kept_at_unix_ms != b.kept_at_unix_ms) {
        return a.kept_at_unix_ms > b.kept_at_unix_ms;
    }
    return a.file.filename().string() > b.file.filename().string();
}

std::optional<ClipFile> read_clip_file(const fs::path& path)
{
    const std::optional<std::string> text = read_file(path);
    if (!text) {
        return std::nullopt;
    }
    return clip_from_json(*text);
}

// The folder's clip files (name -> last write time), from the listing alone.
struct Listing {
    bool folder_exists = false;
    std::map<std::string, std::int64_t> files;
};

Listing list_folder(const fs::path& folder)
{
    Listing l;
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        return l;
    }
    l.folder_exists = true;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) {
            continue;
        }
        std::string name;
        try {
            name = it->path().filename().string();
        } catch (...) {
            continue; // not one of ours (our names are ASCII)
        }
        if (is_clip_file_name(name)) {
            const auto t = it->last_write_time(e2);
            l.files[name] = e2 ? 0 : static_cast<std::int64_t>(t.time_since_epoch().count());
        }
    }
    return l;
}

// The index's rows by file name; nullopt (with why) if missing or broken.
std::optional<std::map<std::string, RecentClip>> read_index(const fs::path& folder, const fs::path& path,
                                                            std::string& why)
{
    const std::optional<std::string> text = read_file(path);
    if (!text) {
        why = "NO INDEX";
        return std::nullopt;
    }
    const juce::var v = parse_json(*text);
    if (!v.isObject()) {
        why = "INDEX BROKEN: NOT JSON";
        return std::nullopt;
    }
    if (v["format"].toString() != index_format || !is_integer(v["version"]) ||
        static_cast<int>(v["version"]) != index_version) {
        why = "INDEX BROKEN: WRONG FORMAT";
        return std::nullopt;
    }
    const juce::Array<juce::var>* list = v["entries"].getArray();
    if (list == nullptr) {
        why = "INDEX BROKEN: NO ENTRIES";
        return std::nullopt;
    }
    std::map<std::string, RecentClip> rows;
    for (const juce::var& e : *list) {
        const std::string file = e["file"].toString().toStdString();
        const auto beats = integer(e["beats"], 1, engine::ClipContents::max_beats);
        const auto notes = integer(e["notes"], 0, 0xFFFFFFFFll);
        const auto hash = parse_hex64(e["hash"].toString().toStdString());
        if (!e.isObject() || !is_clip_file_name(file) || !is_integer(e["file_time"]) || !beats || !notes || !hash ||
            !is_integer(e["kept_at_unix_ms"]) || !e.hasProperty("name")) {
            why = "INDEX BROKEN: BAD ENTRY";
            return std::nullopt;
        }
        RecentClip r;
        r.name = e["name"].toString().toStdString();
        r.file = folder / file;
        r.file_time = static_cast<std::int64_t>(static_cast<juce::int64>(e["file_time"]));
        r.beats = static_cast<std::uint32_t>(*beats);
        r.notes = static_cast<std::uint32_t>(*notes);
        r.kept_at = e["kept_at"].toString().toStdString();
        r.kept_at_unix_ms = static_cast<std::int64_t>(static_cast<juce::int64>(e["kept_at_unix_ms"]));
        r.hash = *hash;
        rows[file] = std::move(r);
    }
    return rows;
}

} // namespace

// ---- The file -----------------------------------------------------------------

std::uint64_t clip_contents_hash(const engine::ClipContents& contents)
{
    return fnv1a(contents_lines(engine::normalize(contents)));
}

std::string clip_json(const engine::ClipContents& contents, const std::string& kept_at, std::int64_t kept_at_unix_ms)
{
    const std::string lines = contents_lines(engine::normalize(contents));
    std::string out = "{\n\"format\": " + quoted(clip_format) + ",\n\"version\": " + std::to_string(clip_version) +
                      ",\n\"kept_at\": " + quoted(kept_at) + ",\n\"kept_at_unix_ms\": " +
                      std::to_string(kept_at_unix_ms) + ",\n\"hash\": " + quoted(hex64(fnv1a(lines))) + ",\n";
    out += lines;
    out += "}\n";
    return out;
}

std::optional<ClipFile> clip_from_json(const std::string& text)
{
    const juce::var v = parse_json(text);
    if (!v.isObject() || v["format"].toString() != clip_format || !is_integer(v["version"])) {
        return std::nullopt;
    }
    const int version = static_cast<int>(v["version"]);
    if (version != 1 && version != clip_version) {
        return std::nullopt;
    }
    ClipFile f;
    engine::ClipContents& c = f.contents;
    if (!v["name"].isString()) {
        return std::nullopt;
    }
    c.name = v["name"].toString().toStdString();
    // Version 1 (before ADR 0323): "bars", each 4 beats (4/4 only then).
    constexpr auto bar = static_cast<std::int64_t>(engine::clip_beats_per_bar);
    const auto beats = version == 1 ? integer(v["bars"], 1, engine::ClipContents::max_beats / bar)
                                    : integer(v["beats"], 1, engine::ClipContents::max_beats);
    const auto step = step_of(v["step"].toString());
    const auto quantize = v.hasProperty("quantize") ? quantize_of(v["quantize"].toString())
                                                    : std::optional<engine::LaunchQuantize>(engine::LaunchQuantize::project);
    if (!beats || !step || !quantize || !is_integer(v["kept_at_unix_ms"])) {
        return std::nullopt;
    }
    c.beats = static_cast<std::uint32_t>(version == 1 ? *beats * bar : *beats);
    c.step = *step;
    c.quantize = *quantize;
    if (v["text"].isString()) { // issue #350
        c.text = v["text"].toString().toStdString();
    }
    if (const juce::Array<juce::var>* rows = v["rows"].getArray()) {
        for (const juce::var& r : *rows) {
            const auto pitch = integer(r, 0, 127);
            if (!pitch) {
                return std::nullopt;
            }
            c.rows.push_back(static_cast<std::uint8_t>(*pitch));
        }
    } else if (v.hasProperty("rows")) {
        return std::nullopt;
    }
    const juce::Array<juce::var>* notes = v["notes"].getArray();
    if (notes == nullptr) {
        return std::nullopt;
    }
    c.notes.reserve(static_cast<std::size_t>(notes->size()));
    for (const juce::var& n : *notes) {
        const juce::Array<juce::var>* a = n.getArray();
        if (a == nullptr || a->size() != 5) {
            return std::nullopt;
        }
        const auto pitch = integer((*a)[0], 0, 127);
        const auto start = integer((*a)[1], 0, 0xFFFFFFFFll);
        const auto length = integer((*a)[2], 1, 0xFFFFFFFFll);
        const auto velocity = integer((*a)[3], 1, 127);
        const auto accent = integer((*a)[4], 0, 1);
        if (!pitch || !start || !length || !velocity || !accent) {
            return std::nullopt;
        }
        engine::ClipNote note;
        note.pitch = static_cast<std::uint8_t>(*pitch);
        note.start = static_cast<engine::ClipTick>(*start);
        note.length = static_cast<engine::ClipTick>(*length);
        note.velocity = static_cast<std::uint8_t>(*velocity);
        note.accent = *accent != 0;
        c.notes.push_back(note);
    }
    c = engine::normalize(std::move(c));
    f.kept_at = v["kept_at"].toString().toStdString();
    f.kept_at_unix_ms = static_cast<std::int64_t>(static_cast<juce::int64>(v["kept_at_unix_ms"]));
    f.hash = clip_contents_hash(c); // of what was read, not trusted from the file
    return f;
}

std::string ClipKeep::describe() const
{
    if (!ok) {
        return "NOT KEPT: " + error;
    }
    if (refreshed) {
        return "KEPT " + name + " AGAIN (UNCHANGED)";
    }
    return "KEPT " + name + " (" + std::to_string(notes) + (notes == 1 ? " NOTE)" : " NOTES)");
}

LoadedClip load_kept_clip(const RecentClip& entry)
{
    const auto start = std::chrono::steady_clock::now();
    LoadedClip out;
    out.file = entry.file;
    try {
        std::error_code ec;
        if (!fs::is_regular_file(entry.file, ec)) {
            out.error = "CLIP MISSING: " + entry.file.filename().string();
        } else if (const std::optional<ClipFile> f = read_clip_file(entry.file)) {
            out.contents = f->contents;
            out.ok = true;
        } else {
            out.error = "BROKEN CLIP: " + entry.file.filename().string();
        }
    } catch (...) {
        out.ok = false;
        out.error = "LOAD FAILED";
    }
    out.milliseconds = ms_since(start);
    return out;
}

engine::ClipId add_kept_clip(engine::Engine& engine, const LoadedClip& loaded)
{
    if (!loaded.ok) {
        return engine::no_clip;
    }
    return engine.clip_store().create(loaded.contents);
}

// ---- ClipLibrary ----------------------------------------------------------------

ClipLibrary::ClipLibrary(ClipLibrarySettings settings) : settings_(std::move(settings))
{
    if (!settings_.now) {
        settings_.now = [] { return std::chrono::system_clock::now(); };
    }
    jobs_.push_back([this] { do_open(); });
    if (settings_.background) {
        thread_ = std::thread([this] { run(); });
    }
}

ClipLibrary::~ClipLibrary()
{
    if (thread_.joinable()) {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        thread_.join(); // after the queue is done
    } else {
        (void)process();
    }
}

fs::path ClipLibrary::default_location()
{
    return app_folder(AppFolder::recent_clips);
}

void ClipLibrary::queue(Job job)
{
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_one();
}

void ClipLibrary::open()
{
    queue([this] { do_open(); });
}

void ClipLibrary::keep(engine::ClipContents contents, KeepDone done)
{
    queue([this, contents = std::move(contents), done = std::move(done)] {
        const ClipKeep k = do_keep(contents);
        {
            std::lock_guard lock(data_mutex_);
            last_keep_ = k;
        }
        if (done) {
            done(k);
        }
    });
}

void ClipLibrary::load(const RecentClip& entry, LoadDone done)
{
    queue([entry, done = std::move(done)] {
        const LoadedClip loaded = load_kept_clip(entry);
        if (done) {
            done(loaded);
        }
    });
}

bool ClipLibrary::process()
{
    std::unique_lock lock(mutex_);
    bool any = false;
    while (work_once(lock)) {
        any = true;
    }
    idle_.notify_all();
    return any;
}

bool ClipLibrary::wait_until_idle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    return idle_.wait_for(lock, timeout, [this] { return !busy_ && jobs_.empty(); });
}

void ClipLibrary::run()
{
    std::unique_lock lock(mutex_);
    for (;;) {
        if (work_once(lock)) {
            continue;
        }
        idle_.notify_all();
        if (stopping_) {
            return;
        }
        wake_.wait(lock);
    }
}

bool ClipLibrary::work_once(std::unique_lock<std::mutex>& lock)
{
    if (jobs_.empty()) {
        return false;
    }
    Job job = std::move(jobs_.front());
    jobs_.pop_front();
    busy_ = true;
    lock.unlock();
    try {
        job();
    } catch (...) {
        // a job never takes the worker down (a throwing callback, ...)
    }
    lock.lock();
    busy_ = false;
    return true;
}

std::vector<RecentClip> ClipLibrary::entries() const
{
    std::lock_guard lock(data_mutex_);
    return entries_;
}

std::size_t ClipLibrary::size() const
{
    std::lock_guard lock(data_mutex_);
    return entries_.size();
}

RecentClipsOpen ClipLibrary::last_open() const
{
    std::lock_guard lock(data_mutex_);
    return last_open_;
}

std::optional<ClipKeep> ClipLibrary::last_keep() const
{
    std::lock_guard lock(data_mutex_);
    return last_keep_;
}

void ClipLibrary::publish(std::vector<RecentClip> entries)
{
    std::sort(entries.begin(), entries.end(), newer);
    {
        std::lock_guard lock(data_mutex_);
        entries_ = std::move(entries);
    }
    revision_.fetch_add(1, std::memory_order_acq_rel);
}

std::string ClipLibrary::write_index(const std::vector<RecentClip>& entries) const
{
    std::string text;
    text.reserve(entries.size() * 220 + 128);
    text += "{\n\"format\": " + quoted(index_format) + ",\n\"version\": " + std::to_string(index_version) +
            ",\n\"entries\": [\n";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const RecentClip& r = entries[i];
        text += "  {\"file\": " + quoted(r.file.filename().string()) + ", \"file_time\": " +
                std::to_string(r.file_time) + ", \"name\": " + quoted(r.name) + ", \"beats\": " +
                std::to_string(r.beats) + ", \"notes\": " + std::to_string(r.notes) + ", \"kept_at\": " +
                quoted(r.kept_at) + ", \"kept_at_unix_ms\": " + std::to_string(r.kept_at_unix_ms) +
                ", \"hash\": " + quoted(hex64(r.hash)) + "}";
        text += i + 1 < entries.size() ? ",\n" : "\n";
    }
    text += "]\n}\n";
    return detail::write_text_atomically(index_path(), text);
}

void ClipLibrary::do_open()
{
    const auto start = std::chrono::steady_clock::now();
    RecentClipsOpen info;
    std::vector<RecentClip> rows;
    try {
        const Listing listing = list_folder(settings_.folder);
        std::optional<std::map<std::string, RecentClip>> indexed = read_index(settings_.folder, index_path(), info.why);
        info.index_found = indexed.has_value();
        info.rebuilt = !indexed;
        if (!indexed) {
            indexed.emplace();
        }
        bool changed = info.rebuilt;
        for (auto it = indexed->begin(); it != indexed->end();) { // files gone
            if (listing.files.find(it->first) == listing.files.end()) {
                it = indexed->erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        for (const auto& [file, time] : listing.files) { // new files, and files written since
            const auto it = indexed->find(file);
            if (it != indexed->end() && it->second.file_time == time) {
                continue;
            }
            ++info.files_read;
            changed = true;
            const std::optional<ClipFile> f = read_clip_file(settings_.folder / file);
            if (!f) {
                ++info.files_skipped;
                if (it != indexed->end()) {
                    indexed->erase(it);
                }
                continue;
            }
            (*indexed)[file] = make_row(settings_.folder / file, time, *f);
        }
        rows.reserve(indexed->size());
        for (auto& [file, row] : *indexed) {
            rows.push_back(std::move(row));
        }
        std::sort(rows.begin(), rows.end(), newer);
        if (changed && listing.folder_exists) {
            info.index_error = write_index(rows);
            info.index_written = info.index_error.empty();
        }
    } catch (const std::exception& e) {
        info.why = std::string("OPEN FAILED: ") + e.what();
    } catch (...) {
        info.why = "OPEN FAILED";
    }
    info.entries = rows.size();
    info.done = true;
    info.milliseconds = ms_since(start);
    {
        std::lock_guard lock(data_mutex_);
        last_open_ = info;
    }
    publish(std::move(rows));
}

ClipKeep ClipLibrary::do_keep(const engine::ClipContents& given)
{
    ClipKeep k;
    try {
        const engine::ClipContents contents = engine::normalize(given);
        k.name = contents.name;
        k.notes = static_cast<std::uint32_t>(contents.notes.size());
        const std::uint64_t hash = clip_contents_hash(contents);
        std::vector<RecentClip> rows = entries();
        // Two keeps in one millisecond: the later one a millisecond on, so
        // newest first holds and names stay unique.
        auto now = std::chrono::time_point_cast<std::chrono::milliseconds>(settings_.now());
        while (std::any_of(rows.begin(), rows.end(), [&](const RecentClip& r) {
            return r.kept_at_unix_ms == static_cast<std::int64_t>(now.time_since_epoch().count());
        })) {
            now += std::chrono::milliseconds(1);
        }
        const UtcTime when = utc(now);

        // Unchanged since an earlier keep: that file, with the new time.
        for (RecentClip& row : rows) {
            if (row.hash != hash) {
                continue;
            }
            const std::optional<ClipFile> f = read_clip_file(row.file);
            if (!f || !(f->contents == contents)) {
                continue; // a hash collision, or the file changed under us
            }
            k.error = detail::write_text_atomically(row.file, clip_json(contents, when.iso, when.unix_ms));
            if (!k.error.empty()) {
                return k;
            }
            k.ok = true;
            k.refreshed = true;
            k.file = row.file;
            row.kept_at = when.iso;
            row.kept_at_unix_ms = when.unix_ms;
            row.file_time = write_time(row.file);
            std::sort(rows.begin(), rows.end(), newer);
            (void)write_index(rows); // a failure leaves an older index: the next open reconciles it
            publish(std::move(rows));
            return k;
        }

        std::error_code ec;
        fs::create_directories(settings_.folder, ec);
        if (!fs::is_directory(settings_.folder, ec)) {
            k.error = "CANNOT MAKE FOLDER " + settings_.folder.string();
            return k;
        }
        const std::string base = "clip-" + when.name;
        for (int n = 1;; ++n) {
            k.file = settings_.folder / ((n == 1 ? base : base + "-" + std::to_string(n)) + ".json");
            fs::path part = k.file;
            part += ".part";
            if (!fs::exists(k.file, ec) && !fs::exists(part, ec)) {
                break;
            }
            if (n > 9999) {
                k.error = "NO FREE FILE NAME FOR " + base;
                return k;
            }
        }
        k.error = detail::write_text_atomically(k.file, clip_json(contents, when.iso, when.unix_ms));
        if (!k.error.empty()) {
            return k;
        }
        k.ok = true;
        ClipFile f;
        f.contents = contents;
        f.kept_at = when.iso;
        f.kept_at_unix_ms = when.unix_ms;
        f.hash = hash;
        rows.push_back(make_row(k.file, write_time(k.file), f));
        std::sort(rows.begin(), rows.end(), newer);
        (void)write_index(rows);
        publish(std::move(rows));
    } catch (const std::exception& e) {
        k.ok = false;
        k.error = std::string("KEEP FAILED: ") + e.what();
    } catch (...) {
        k.ok = false;
        k.error = "KEEP FAILED";
    }
    return k;
}

} // namespace pun::platform
