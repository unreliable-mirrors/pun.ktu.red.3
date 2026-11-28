// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/recent_sounds.hpp>

#include "take_files.hpp"

#include <pun/engine/resampler.hpp>
#include <pun/engine/take.hpp>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* index_format = "pun.ktu.red.3 recent sounds";
constexpr int index_version = 1;

double ms_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

bool ends_with(const std::string& s, const char* tail)
{
    const std::size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

std::string stem_of(const std::string& sidecar) { return sidecar.substr(0, sidecar.size() - 5); } // "...json"

// Usable as a row: names its audio, and the audio's shape makes sense.
bool usable(const TakeMetadata& m)
{
    return !m.audio.empty() && m.sample_rate > 0.0 && std::isfinite(m.sample_rate) && m.channels >= 1 &&
           m.channels <= engine::Sample::max_channels && m.frames > 0;
}

std::string json_string(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    return out + "\"";
}

// A row from a sidecar (read or from the index), in `folder`.
RecentSound make_row(const fs::path& folder, const std::string& sidecar, std::int64_t sidecar_time, TakeMetadata m)
{
    RecentSound r;
    r.name = stem_of(sidecar);
    r.metadata = folder / sidecar;
    r.audio = folder / fs::path(m.audio).filename(); // never outside the folder
    r.sidecar_time = sidecar_time;
    r.take = std::move(m);
    return r;
}

bool newer(const RecentSound& a, const RecentSound& b)
{
    if (a.take.kept_at_unix_ms != b.take.kept_at_unix_ms) {
        return a.take.kept_at_unix_ms > b.take.kept_at_unix_ms;
    }
    return a.name > b.name;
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
    file.read(text.data(), static_cast<std::streamsize>(size)); // one block: a take is up to 12 MB
    if (file.gcount() != static_cast<std::streamsize>(size)) {
        return std::nullopt;
    }
    return text;
}

// The folder's sidecars (name -> last write time) and WAV names. Names and
// times come from the directory listing: no file is opened.
struct Listing {
    bool folder_exists = false;
    std::map<std::string, std::int64_t> sidecars;
    std::set<std::string> wavs;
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
        if (name.rfind("take-", 0) == 0 && ends_with(name, ".json")) {
            const auto t = it->last_write_time(e2);
            l.sidecars[name] = e2 ? 0 : static_cast<std::int64_t>(t.time_since_epoch().count());
        } else if (ends_with(name, ".wav")) {
            l.wavs.insert(name);
        }
    }
    return l;
}

// The index's rows; nullopt (with why) if it is missing or broken.
std::optional<std::map<std::string, RecentSound>> read_index(const fs::path& folder, const fs::path& path,
                                                             std::string& why)
{
    const std::optional<std::string> text = read_file(path);
    if (!text) {
        why = "NO INDEX";
        return std::nullopt;
    }
    juce::var v;
    const juce::Result parsed = juce::JSON::parse(juce::String::fromUTF8(text->data(), static_cast<int>(text->size())), v);
    if (parsed.failed() || !v.isObject()) {
        why = "INDEX BROKEN: NOT JSON";
        return std::nullopt;
    }
    if (v["format"].toString() != index_format || static_cast<int>(v["version"]) != index_version) {
        why = "INDEX BROKEN: WRONG FORMAT";
        return std::nullopt;
    }
    const juce::Array<juce::var>* list = v["entries"].getArray();
    if (list == nullptr) {
        why = "INDEX BROKEN: NO ENTRIES";
        return std::nullopt;
    }
    std::map<std::string, RecentSound> rows;
    for (const juce::var& e : *list) {
        std::optional<TakeMetadata> m = detail::take_metadata_from_json(e);
        const std::string sidecar = e["sidecar"].toString().toStdString();
        if (!m || !usable(*m) || sidecar.rfind("take-", 0) != 0 || !ends_with(sidecar, ".json") ||
            sidecar.find_first_of("/\\:") != std::string::npos || !e.hasProperty("sidecar_time")) {
            why = "INDEX BROKEN: BAD ENTRY";
            return std::nullopt;
        }
        const auto time = static_cast<std::int64_t>(static_cast<juce::int64>(e["sidecar_time"]));
        rows[sidecar] = make_row(folder, sidecar, time, std::move(*m));
    }
    return rows;
}

// Reads a WAV as written by the take library: RIFF/WAVE, IEEE float 32,
// mono or stereo. Empty (with why) if it is not one.
std::shared_ptr<const engine::Sample> read_take_wav(const fs::path& path, std::string& error)
{
    const std::optional<std::string> bytes = read_file(path);
    if (!bytes) {
        error = "CANNOT READ " + path.filename().string();
        return nullptr;
    }
    const std::string& b = *bytes;
    const auto u16 = [&](std::size_t at) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(b[at])) |
               static_cast<std::uint32_t>(static_cast<unsigned char>(b[at + 1])) << 8;
    };
    const auto u32 = [&](std::size_t at) { return u16(at) | u16(at + 2) << 16; };
    if (b.size() < 12 || b.compare(0, 4, "RIFF") != 0 || b.compare(8, 4, "WAVE") != 0) {
        error = "BROKEN WAV: NOT A WAV FILE";
        return nullptr;
    }
    std::uint32_t format = 0, channels = 0, rate = 0, bits = 0;
    bool have_fmt = false;
    std::size_t data_at = 0, data_bytes = 0;
    bool have_data = false;
    for (std::size_t at = 12; at + 8 <= b.size();) {
        const std::string id = b.substr(at, 4);
        const std::size_t size = u32(at + 4);
        const std::size_t body = at + 8;
        if (id == "fmt " && size >= 16 && body + 16 <= b.size()) {
            format = u16(body);
            channels = u16(body + 2);
            rate = u32(body + 4);
            bits = u16(body + 14);
            have_fmt = true;
        } else if (id == "data") {
            data_at = body;
            if (size > b.size() - body) {
                error = "BROKEN WAV: TRUNCATED";
                return nullptr;
            }
            data_bytes = size;
            have_data = true;
            break;
        }
        at = body + size + (size & 1u);
    }
    if (!have_fmt || !have_data) {
        error = "BROKEN WAV: NO FORMAT OR DATA";
        return nullptr;
    }
    if (format != 3 || bits != 32 || channels < 1 || channels > engine::Sample::max_channels || rate == 0) {
        error = "UNSUPPORTED WAV (" + std::to_string(channels) + " CH, " + std::to_string(bits) + " BIT, FORMAT " +
                std::to_string(format) + ")";
        return nullptr;
    }
    const std::size_t frames = data_bytes / (4u * channels);
    if (frames == 0) {
        error = "BROKEN WAV: NO AUDIO";
        return nullptr;
    }
    std::vector<float> data[2];
    for (std::uint32_t c = 0; c < channels; ++c) {
        data[c].resize(frames);
    }
    const char* p = b.data() + data_at;
    for (std::size_t i = 0; i < frames; ++i) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memcpy(&data[c][i], p, sizeof(float)); // little-endian, as written
            p += sizeof(float);
        }
    }
    return channels == 2 ? engine::Sample::make_stereo(rate, data[0], data[1]) : engine::Sample::make_mono(rate, data[0]);
}

} // namespace

// ---- Loading ----------------------------------------------------------------

LoadedSound load_recent_sound(const RecentSound& entry, double engine_rate)
{
    const auto start = std::chrono::steady_clock::now();
    LoadedSound out;
    out.name = entry.name;
    out.origin = SoundOrigin::take;
    out.snap = engine::TrimSnap::sixteenth;
    out.path = entry.audio;
    out.metadata = entry.metadata;
    out.format = "WAV";
    out.bits = 32;
    try {
        std::error_code ec;
        if (!fs::is_regular_file(entry.audio, ec)) {
            out.error = "AUDIO MISSING: " + entry.audio.filename().string();
            return out;
        }
        std::shared_ptr<const engine::Sample> sound = read_take_wav(entry.audio, out.error);
        if (sound == nullptr) {
            return out;
        }
        out.file_rate = sound->sample_rate();
        out.original = sound; // converted again from this if the device rate changes
        sound = detail::convert_to_rate(sound, engine_rate);
        out.resampled = sound != out.original;
        const TakeMetadata& m = entry.take;
        const bool tempo_ok = m.tempo_bpm > 0.0 && std::isfinite(m.tempo_bpm) && m.beats_per_bar > 0;
        out.shape = engine::take_shape(sound->frames(), sound->sample_rate(), tempo_ok ? m.tempo_bpm : 120.0,
                                       tempo_ok ? m.beats_per_bar : 4u);
        out.root_note = static_cast<std::uint8_t>(std::clamp(m.root_note, 0, 127));
        out.root_cents = std::isfinite(m.root_cents) ? std::clamp(m.root_cents, -100.0, 100.0) : 0.0;
        out.root_state = m.root_state;
        out.sound = std::move(sound);
        out.ok = true;
    } catch (const std::exception& e) {
        out = LoadedSound{};
        out.name = entry.name;
        out.error = std::string("LOAD FAILED: ") + e.what();
    } catch (...) {
        out = LoadedSound{};
        out.name = entry.name;
        out.error = "LOAD FAILED";
    }
    out.milliseconds = ms_since(start);
    return out;
}

// ---- RecentSounds -----------------------------------------------------------

RecentSounds::RecentSounds(RecentSoundsSettings settings) : settings_(std::move(settings))
{
    jobs_.push_back([this] { do_open(); });
    if (settings_.background) {
        thread_ = std::thread([this] { run(); });
    }
}

RecentSounds::~RecentSounds()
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

void RecentSounds::queue(Job job)
{
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_one();
}

void RecentSounds::open()
{
    queue([this] { do_open(); });
}

std::uint64_t expect_reloaded_take(engine::Engine& engine, TakeLibrary* library, const LoadedSound& loaded,
                                   std::uint64_t previous)
{
    if (!loaded.ok || loaded.sound == nullptr || loaded.origin != SoundOrigin::take) {
        return 0;
    }
    engine::ReloadedTake take;
    take.source = loaded.sound;
    take.root_by_hand = loaded.root_by_hand();
    take.note = loaded.root_note;
    take.cents = loaded.root_cents;
    std::string state = loaded.root_state;
    if (library != nullptr && previous != 0) {
        if (const auto r = library->root(previous)) {
            take.root_by_hand = r->origin == engine::RootOrigin::by_hand;
            take.note = r->note;
            take.cents = r->cents;
        }
    }
    const std::uint64_t id = engine.expect_reloaded_take(take);
    if (library != nullptr && id != 0) {
        // The sidecar holds the stored root (a conversion's last root, if not
        // yet written, is written at the first root the engine posts).
        library->adopt(id, loaded.path, loaded.metadata, loaded.shape.bars, state, loaded.root_note, loaded.root_cents);
    }
    return id;
}

std::uint64_t publish_reconverted(engine::Engine& engine, TakeLibrary* library, engine::ProjectSnapshot& project,
                                  engine::SoundSlot slot, const LoadedSound& converted, std::uint64_t previous)
{
    if (!converted.ok || converted.sound == nullptr) {
        return 0;
    }
    // A new source starts its root over: a root by hand is taken over below.
    const engine::Engine::KeyStatus key = engine.key_status(slot);
    const bool by_hand = key.keyed && key.origin == engine::RootOrigin::by_hand;
    const std::uint64_t id = expect_reloaded_take(engine, library, converted, previous);
    engine::SamplerSound sound = engine::sound_of(project.zone, slot);
    // The loop, like S and E (reconvert_sound), scaled to the new length.
    const std::int64_t before = sound.source != nullptr ? sound.source->frames() : 0;
    const std::int64_t after = converted.sound->frames();
    const auto scale = [&](std::int64_t f) {
        if (f < 0 || before <= 0) {
            return f; // the end of the source stays the end
        }
        return std::clamp<std::int64_t>(
            std::llround(static_cast<double>(f) * static_cast<double>(after) / static_cast<double>(before)), 0, after);
    };
    sound.loop.start = scale(sound.loop.start);
    sound.loop.end = scale(sound.loop.end);
    sound.source = converted.sound;
    sound.sample = converted.sound;
    sound.shape = converted.shape;
    sound.shape_readout = engine::ShapeReadout{};
    engine::set_sound(project.zone, slot, sound);
    engine.publish(std::make_unique<engine::ProjectSnapshot>(project));
    if (by_hand && engine.key_status(slot).origin != engine::RootOrigin::by_hand) {
        (void)engine.set_root(key.root_note, key.root_cents, slot); // a file (a take keeps it through its link)
    }
    return id;
}

void RecentSounds::take_written(const TakeWrite& write)
{
    if (!write.ok) {
        return; // nothing new on disk
    }
    queue([this, write] { do_update(write); });
}

void RecentSounds::load(const RecentSound& entry, double engine_rate, LoadDone done)
{
    queue([entry, engine_rate, done = std::move(done)] {
        const LoadedSound loaded = load_recent_sound(entry, engine_rate);
        if (done) {
            done(loaded);
        }
    });
}

void RecentSounds::load_file(const fs::path& path, double engine_rate, double tempo_bpm, std::uint32_t beats_per_bar,
                             LoadDone done)
{
    queue([path, engine_rate, tempo_bpm, beats_per_bar, done = std::move(done)] {
        const LoadedSound loaded = load_sound_file(path, engine_rate, tempo_bpm, beats_per_bar);
        if (done) {
            done(loaded);
        }
    });
}

void RecentSounds::reconvert(LoadedSound loaded, const engine::SoundShape& shape, double engine_rate, LoadDone done)
{
    queue([loaded = std::move(loaded), shape, engine_rate, done = std::move(done)] {
        const LoadedSound converted = reconvert_sound(loaded, shape, engine_rate);
        if (done) {
            done(converted);
        }
    });
}

bool RecentSounds::process()
{
    std::unique_lock lock(mutex_);
    bool any = false;
    while (work_once(lock)) {
        any = true;
    }
    idle_.notify_all();
    return any;
}

bool RecentSounds::wait_until_idle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    return idle_.wait_for(lock, timeout, [this] { return !busy_ && jobs_.empty(); });
}

void RecentSounds::run()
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

bool RecentSounds::work_once(std::unique_lock<std::mutex>& lock)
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
        // a job never takes the worker down (a throwing load callback, ...)
    }
    lock.lock();
    busy_ = false;
    return true;
}

std::vector<RecentSound> RecentSounds::entries() const
{
    std::lock_guard lock(data_mutex_);
    return entries_;
}

std::size_t RecentSounds::size() const
{
    std::lock_guard lock(data_mutex_);
    return entries_.size();
}

RecentSoundsOpen RecentSounds::last_open() const
{
    std::lock_guard lock(data_mutex_);
    return last_open_;
}

void RecentSounds::publish(std::vector<RecentSound> entries)
{
    std::sort(entries.begin(), entries.end(), newer);
    {
        std::lock_guard lock(data_mutex_);
        entries_ = std::move(entries);
    }
    revision_.fetch_add(1, std::memory_order_acq_rel);
}

std::string RecentSounds::write_index(const std::vector<RecentSound>& entries) const
{
    std::string text;
    text.reserve(entries.size() * 800 + 128);
    text += "{\n\"format\": ";
    text += json_string(index_format);
    text += ",\n\"version\": " + std::to_string(index_version) + ",\n\"entries\": [\n";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const RecentSound& r = entries[i];
        const std::string extra = "  \"sidecar\": " + json_string(r.metadata.filename().string()) +
                                  ",\n  \"sidecar_time\": " + std::to_string(r.sidecar_time) + ",\n";
        std::string object = detail::take_metadata_json(r.take, extra);
        while (!object.empty() && object.back() == '\n') {
            object.pop_back();
        }
        text += object;
        text += i + 1 < entries.size() ? ",\n" : "\n";
    }
    text += "]\n}\n";
    return detail::write_text_atomically(index_path(), text);
}

void RecentSounds::do_open()
{
    const auto start = std::chrono::steady_clock::now();
    RecentSoundsOpen info;
    std::vector<RecentSound> rows;
    try {
        const Listing listing = list_folder(settings_.folder);
        std::optional<std::map<std::string, RecentSound>> indexed = read_index(settings_.folder, index_path(), info.why);
        info.index_found = indexed.has_value();
        info.rebuilt = !indexed;
        if (!indexed) {
            indexed.emplace();
        }
        bool changed = info.rebuilt;
        // Entries whose sidecar is gone.
        for (auto it = indexed->begin(); it != indexed->end();) {
            if (listing.sidecars.find(it->first) == listing.sidecars.end()) {
                it = indexed->erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        // New sidecars, and sidecars written since (a root rewrite).
        for (const auto& [sidecar, time] : listing.sidecars) {
            const auto it = indexed->find(sidecar);
            if (it != indexed->end() && it->second.sidecar_time == time) {
                continue;
            }
            ++info.sidecars_read;
            std::optional<TakeMetadata> m = read_take_metadata(settings_.folder / sidecar);
            changed = true;
            if (!m || !usable(*m)) {
                ++info.sidecars_skipped;
                if (it != indexed->end()) {
                    indexed->erase(it);
                }
                continue;
            }
            (*indexed)[sidecar] = make_row(settings_.folder, sidecar, time, std::move(*m));
        }
        rows.reserve(indexed->size());
        for (auto& [sidecar, row] : *indexed) {
            row.audio_missing = listing.wavs.find(row.audio.filename().string()) == listing.wavs.end();
            info.audio_missing += row.audio_missing ? 1 : 0;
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

void RecentSounds::do_update(const TakeWrite& write)
{
    try {
        std::error_code ec;
        if (!fs::equivalent(write.metadata.parent_path(), settings_.folder, ec) || ec) {
            return; // another folder's take
        }
        const std::string sidecar = write.metadata.filename().string();
        std::optional<TakeMetadata> m = read_take_metadata(write.metadata);
        if (!m || !usable(*m)) {
            return;
        }
        const auto t = fs::last_write_time(write.metadata, ec);
        RecentSound row = make_row(settings_.folder, sidecar, ec ? 0 : static_cast<std::int64_t>(t.time_since_epoch().count()),
                                   std::move(*m));
        row.audio_missing = !fs::is_regular_file(row.audio, ec);
        std::vector<RecentSound> rows = entries();
        const auto it = std::find_if(rows.begin(), rows.end(), [&](const RecentSound& r) { return r.name == row.name; });
        if (it != rows.end()) {
            *it = std::move(row);
        } else {
            rows.insert(rows.begin(), std::move(row));
        }
        std::sort(rows.begin(), rows.end(), newer);
        (void)write_index(rows); // a failure leaves an older index: the next open reconciles it
        publish(std::move(rows));
    } catch (...) {
        // the next open reads it from the folder
    }
}

} // namespace pun::platform
