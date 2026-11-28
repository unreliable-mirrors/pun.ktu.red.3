// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/take_library.hpp>

#include "take_files.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr int metadata_version = 1;

std::string number(double v)
{
    if (!std::isfinite(v)) {
        return "0";
    }
    std::array<char, 64> buf{};
    const auto r = std::to_chars(buf.data(), buf.data() + buf.size(), v); // shortest exact form
    return std::string(buf.data(), r.ptr);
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

std::string megabytes(std::uintmax_t bytes)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(1);
    s << static_cast<double>(bytes) / (1024.0 * 1024.0) << " MB";
    return s.str();
}

const char* origin_name(engine::RootOrigin origin)
{
    switch (origin) {
    case engine::RootOrigin::given: return "given";
    case engine::RootOrigin::detected: return "detected";
    case engine::RootOrigin::unknown: return "unknown";
    case engine::RootOrigin::by_hand: return "by hand";
    }
    return "given";
}

// "analyzing" until a result (or a root by hand) lands.
std::string root_state(const std::optional<engine::TakeRoot>& root)
{
    if (!root || (root->analyzing && root->origin == engine::RootOrigin::given)) {
        return "analyzing";
    }
    return origin_name(root->origin);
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

void put_u16(std::vector<unsigned char>& out, std::uint16_t v)
{
    out.push_back(static_cast<unsigned char>(v & 0xFF));
    out.push_back(static_cast<unsigned char>(v >> 8));
}

void put_u32(std::vector<unsigned char>& out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
    }
}

void put_tag(std::vector<unsigned char>& out, const char* tag) { out.insert(out.end(), tag, tag + 4); }

// The WAV header for 32-bit float: RIFF, fmt (18 bytes), fact, data.
std::vector<unsigned char> wav_header(std::uint16_t channels, std::uint32_t rate, std::uint32_t frames)
{
    const auto block_align = static_cast<std::uint16_t>(channels * 4);
    const std::uint32_t data_bytes = frames * block_align;
    std::vector<unsigned char> h;
    put_tag(h, "RIFF");
    put_u32(h, 4 + (8 + 18) + 12 + (8 + data_bytes)); // data_bytes is a multiple of 4: no pad byte
    put_tag(h, "WAVE");
    put_tag(h, "fmt ");
    put_u32(h, 18);
    put_u16(h, 3); // WAVE_FORMAT_IEEE_FLOAT
    put_u16(h, channels);
    put_u32(h, rate);
    put_u32(h, rate * block_align);
    put_u16(h, block_align);
    put_u16(h, 32);
    put_u16(h, 0); // cbSize
    put_tag(h, "fact");
    put_u32(h, 4);
    put_u32(h, frames);
    put_tag(h, "data");
    put_u32(h, data_bytes);
    return h;
}

constexpr std::uintmax_t wav_header_bytes = 12 + 8 + 18 + 12 + 8;

// Writes `bytes` to `path` through a temporary file and a rename. Empty on
// success, else why not. Leaves no temporary file behind.
template <typename WriteBody>
std::string write_atomically(const fs::path& path, WriteBody&& body)
{
    fs::path part = path;
    part += ".part";
    std::string error;
    {
        std::ofstream file(part, std::ios::binary | std::ios::trunc);
        if (!file) {
            error = "CANNOT CREATE " + part.filename().string();
        } else {
            body(file);
            file.flush();
            if (!file) {
                error = "WRITE FAILED (DISK FULL?): " + path.filename().string();
            }
            file.close();
            if (error.empty() && file.fail()) {
                error = "WRITE FAILED (DISK FULL?): " + path.filename().string();
            }
        }
    }
    std::error_code ec;
    if (error.empty()) {
        // Replaces an existing file. On Windows that fails while another
        // thread has the file open (the RECENT SOUNDS index reading a
        // sidecar as its root is rewritten, issue #72); a reader holds it
        // for one short read, so the rename is tried again for a while.
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (;;) {
            fs::rename(part, path, ec);
            if (!ec || std::chrono::steady_clock::now() >= give_up) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (ec) {
            error = "CANNOT RENAME " + part.filename().string() + ": " + ec.message();
        }
    }
    if (!error.empty()) {
        fs::remove(part, ec);
    }
    return error;
}

// `extra`: more `  "key": value,` lines, before the root (the RECENT SOUNDS index).
std::string sidecar_text(const TakeMetadata& m, const std::string& extra = {})
{
    std::ostringstream s;
    s << "{\n"
      << "  \"format\": \"pun.ktu.red.3 take\",\n"
      << "  \"version\": " << m.version << ",\n"
      << "  \"audio\": " << quoted(m.audio) << ",\n"
      << "  \"kept_at\": " << quoted(m.kept_at) << ",\n"
      << "  \"kept_at_unix_ms\": " << m.kept_at_unix_ms << ",\n"
      << "  \"track\": " << m.track << ",\n"
      << "  \"bars\": " << number(m.bars) << ",\n"
      << "  \"take_bars\": " << m.take_bars << ",\n"
      << "  \"tempo_bpm\": " << number(m.tempo_bpm) << ",\n"
      << "  \"beats_per_bar\": " << m.beats_per_bar << ",\n"
      << "  \"at_press\": " << (m.at_press ? "true" : "false") << ",\n"
      << "  \"sample_rate\": " << number(m.sample_rate) << ",\n"
      << "  \"channels\": " << m.channels << ",\n"
      << "  \"frames\": " << m.frames << ",\n"
      << "  \"seconds\": " << number(m.seconds) << ",\n"
      << "  \"padded_frames\": " << m.padded_frames << ",\n"
      << extra
      << "  \"root\": {\n"
      << "    \"state\": " << quoted(m.root_state) << ",\n"
      << "    \"note\": " << m.root_note << ",\n"
      << "    \"name\": " << quoted(m.root_name) << ",\n"
      << "    \"cents\": " << number(m.root_cents) << "\n"
      << "  }\n"
      << "}\n";
    return s.str();
}

void set_root(TakeMetadata& m, const std::optional<engine::TakeRoot>& root)
{
    m.root_state = root_state(root);
    m.root_note = root ? root->note : 60;
    m.root_name = take_note_name(m.root_note);
    m.root_cents = root ? root->cents : 0.0;
}

std::string write_sidecar(const fs::path& path, const TakeMetadata& m)
{
    const std::string text = sidecar_text(m);
    return write_atomically(path, [&](std::ofstream& f) { f.write(text.data(), static_cast<std::streamsize>(text.size())); });
}

} // namespace

namespace detail {

std::string write_text_atomically(const fs::path& path, const std::string& text)
{
    return write_atomically(path, [&](std::ofstream& f) { f.write(text.data(), static_cast<std::streamsize>(text.size())); });
}

std::string take_metadata_json(const TakeMetadata& m, const std::string& extra) { return sidecar_text(m, extra); }

} // namespace detail

std::string take_note_name(int note)
{
    static const char* const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    note = std::clamp(note, 0, 127);
    return std::string(names[note % 12]) + std::to_string(note / 12 - 2);
}

std::string TakeWrite::describe() const
{
    if (!ok) {
        return "NOT SAVED: " + error;
    }
    if (kind == Kind::root) {
        return "SAVED " + metadata.filename().string() + ": ROOT " + take_note_name(root_note) + " (" + root_state + ")";
    }
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(2);
    s << "SAVED " << audio.filename().string() << " (" << bars << " BARS, " << megabytes(bytes) << ")";
    return s.str();
}

// ---- TakeLibrary ------------------------------------------------------------

TakeLibrary::TakeLibrary(TakeLibrarySettings settings) : settings_(std::move(settings))
{
    if (!settings_.free_space) {
        settings_.free_space = [](const fs::path& p) -> std::optional<std::uintmax_t> {
            std::error_code ec;
            const fs::space_info info = fs::space(p, ec);
            if (ec) {
                return std::nullopt;
            }
            return info.available;
        };
    }
    if (settings_.background) {
        thread_ = std::thread([this] { run(); });
    }
}

TakeLibrary::~TakeLibrary()
{
    if (thread_.joinable()) {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        thread_.join(); // after the queue is written
    } else {
        (void)process();
    }
}

fs::path TakeLibrary::default_location()
{
    const juce::File folder = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                                  .getChildFile("pun.ktu.red.3")
                                  .getChildFile("recent-sounds");
    return fs::path(folder.getFullPathName().toWideCharPointer());
}

void TakeLibrary::take_kept(const engine::KeptTake& take)
{
    if (take.sound == nullptr) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        Entry& e = entries_[take.id];
        e.take = take;
        to_write_.push_back(take.id);
    }
    wake_.notify_one();
}

void TakeLibrary::take_root(std::uint64_t id, const engine::TakeRoot& root)
{
    {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(id);
        if (it == entries_.end()) {
            return; // not ours, or its write failed
        }
        if (it->second.adopted) {
            const std::string state = root_state(root);
            if (state == "analyzing") {
                return; // the stored root stays until a result or a root by hand lands
            }
            if (!it->second.root_dirty && state == it->second.disk_state && root.note == it->second.disk_note &&
                root.cents == it->second.disk_cents) {
                return; // the sidecar holds it already
            }
        }
        it->second.root = root;
        it->second.have_root = true;
        it->second.root_dirty = true;
    }
    wake_.notify_one();
}

void TakeLibrary::adopt(std::uint64_t id, const fs::path& audio, const fs::path& sidecar, double bars,
                        const std::string& stored_state, std::uint8_t stored_note, double stored_cents)
{
    if (id == 0) {
        return;
    }
    std::lock_guard lock(mutex_);
    Entry& e = entries_[id];
    e = Entry{};
    e.adopted = true;
    e.written = true; // its files are on disk; only its sidecar is rewritten
    e.disk_state = stored_state;
    e.disk_note = stored_note;
    e.disk_cents = stored_cents;
    e.files.kind = TakeWrite::Kind::take;
    e.files.ok = true;
    e.files.id = id;
    e.files.audio = audio;
    e.files.metadata = sidecar;
    e.files.bars = bars;
    e.files.root_note = stored_note;
    e.files.root_state = stored_state;
    std::error_code ec;
    const auto size = fs::file_size(audio, ec);
    e.files.bytes = ec ? 0 : size;
}

std::optional<engine::TakeRoot> TakeLibrary::root(std::uint64_t id) const
{
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(id);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    const Entry& e = it->second;
    if (e.have_root) {
        return e.root;
    }
    if (!e.adopted) {
        return std::nullopt;
    }
    engine::TakeRoot r;
    r.note = e.disk_note;
    r.cents = e.disk_cents;
    r.origin = e.disk_state == "by hand"    ? engine::RootOrigin::by_hand
               : e.disk_state == "detected" ? engine::RootOrigin::detected
               : e.disk_state == "unknown"  ? engine::RootOrigin::unknown
                                            : engine::RootOrigin::given;
    return r;
}

bool TakeLibrary::process()
{
    std::unique_lock lock(mutex_);
    bool any = false;
    while (work_once(lock)) {
        any = true;
    }
    idle_.notify_all();
    return any;
}

bool TakeLibrary::wait_until_idle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    return idle_.wait_for(lock, timeout, [this] {
        if (busy_ || !to_write_.empty()) {
            return false;
        }
        return std::none_of(entries_.begin(), entries_.end(),
                            [](const auto& kv) { return kv.second.written && kv.second.root_dirty; });
    });
}

std::optional<TakeWrite> TakeLibrary::last_write() const
{
    std::lock_guard lock(mutex_);
    return last_;
}

TakeLibrary::Stats TakeLibrary::stats() const
{
    std::lock_guard lock(mutex_);
    return stats_;
}

TakeWrite TakeLibrary::files(std::uint64_t id) const
{
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(id);
    return it != entries_.end() && it->second.written ? it->second.files : TakeWrite{};
}

void TakeLibrary::run()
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

bool TakeLibrary::work_once(std::unique_lock<std::mutex>& lock)
{
    if (!to_write_.empty()) {
        const std::uint64_t id = to_write_.front();
        to_write_.pop_front();
        const auto it = entries_.find(id);
        if (it == entries_.end()) {
            return true;
        }
        const engine::KeptTake take = it->second.take;
        const std::optional<engine::TakeRoot> root =
            it->second.have_root ? std::optional<engine::TakeRoot>(it->second.root) : std::nullopt;
        it->second.root_dirty = false; // this root goes in the first sidecar
        busy_ = true;
        lock.unlock();
        TakeWrite w = write_take(take, root);
        lock.lock();
        const auto now = entries_.find(id);
        if (now != entries_.end()) {
            if (w.ok) {
                now->second.written = true;
                now->second.files = w;
                now->second.take.sound.reset(); // the audio is on disk: free it (if the engine has let go)
            } else {
                entries_.erase(now); // later roots for it are dropped
            }
        }
        report(lock, w);
        busy_ = false;
        return true;
    }
    for (auto& [id, e] : entries_) {
        if (!e.written || !e.root_dirty) {
            continue;
        }
        e.root_dirty = false;
        const Entry copy = e;
        busy_ = true;
        lock.unlock();
        TakeWrite w = write_root(copy, copy.root);
        lock.lock();
        if (const auto now = entries_.find(id); w.ok && now != entries_.end() && now->second.adopted) {
            now->second.disk_state = w.root_state;
            now->second.disk_note = copy.root.note;
            now->second.disk_cents = copy.root.cents;
        }
        report(lock, w);
        busy_ = false;
        return true;
    }
    return false;
}

void TakeLibrary::set_listener(std::function<void(const TakeWrite&)> listener)
{
    std::lock_guard lock(listener_mutex_);
    listener_ = std::move(listener);
}

void TakeLibrary::report(std::unique_lock<std::mutex>& lock, const TakeWrite& w)
{
    last_ = w;
    if (!w.ok) {
        ++stats_.failures;
    } else if (w.kind == TakeWrite::Kind::take) {
        ++stats_.takes_written;
    } else {
        ++stats_.roots_written;
    }
    lock.unlock();
    {
        std::lock_guard listening(listener_mutex_);
        if (listener_) {
            try {
                listener_(w);
            } catch (...) {
                // a listener that throws does not stop the writing
            }
        }
    }
    lock.lock();
}

namespace {

TakeMetadata metadata_of(const engine::KeptTake& take, const UtcTime& when, const std::string& audio_name,
                         const std::optional<engine::TakeRoot>& root)
{
    TakeMetadata m;
    m.version = metadata_version;
    m.audio = audio_name;
    m.kept_at = when.iso;
    m.kept_at_unix_ms = when.unix_ms;
    m.track = take.track;
    m.bars = take.bars;
    m.take_bars = take.take_bars;
    m.tempo_bpm = take.tempo_bpm;
    m.beats_per_bar = take.beats_per_bar;
    m.at_press = take.at_press;
    m.sample_rate = take.sound->sample_rate();
    m.channels = take.sound->channel_count();
    m.frames = take.sound->frames();
    m.seconds = static_cast<double>(m.frames) / m.sample_rate;
    m.padded_frames = take.padded_frames;
    set_root(m, root);
    return m;
}

} // namespace

TakeWrite TakeLibrary::write_take(const engine::KeptTake& take, const std::optional<engine::TakeRoot>& root)
{
    TakeWrite w;
    w.kind = TakeWrite::Kind::take;
    w.id = take.id;
    w.bars = take.bars;
    try {
        const engine::Sample& sound = *take.sound;
        const auto channels = static_cast<std::uint16_t>(sound.channel_count());
        const std::int64_t frames = sound.frames();
        const auto rate = static_cast<std::uint32_t>(std::lround(sound.sample_rate()));
        const std::uintmax_t data_bytes = static_cast<std::uintmax_t>(frames) * channels * 4u;
        w.bytes = wav_header_bytes + data_bytes;
        if (data_bytes > 0xFFFFFFF0u) {
            w.error = "TAKE TOO LONG FOR A WAV FILE";
            return w;
        }

        std::error_code ec;
        fs::create_directories(settings_.folder, ec);
        if (ec || !fs::is_directory(settings_.folder, ec)) {
            w.error = "CANNOT MAKE FOLDER " + settings_.folder.string() + (ec ? ": " + ec.message() : std::string());
            return w;
        }
        if (const auto free = settings_.free_space(settings_.folder);
            free && *free < w.bytes + 4096u + settings_.reserve_bytes) {
            w.error = "DISK FULL: " + megabytes(w.bytes) + " TAKE, " + megabytes(*free) + " FREE";
            return w;
        }

        // A unique name: the UTC time kept and the track, then -2, -3...
        const UtcTime when = utc(take.kept_at);
        const std::string base = "take-" + when.name + "-t" + std::to_string(take.track + 1);
        for (int n = 1;; ++n) {
            const std::string stem = n == 1 ? base : base + "-" + std::to_string(n);
            w.audio = settings_.folder / (stem + ".wav");
            w.metadata = settings_.folder / (stem + ".json");
            fs::path part = w.audio;
            part += ".part";
            if (!fs::exists(w.audio, ec) && !fs::exists(w.metadata, ec) && !fs::exists(part, ec)) {
                break;
            }
            if (n > 9999) {
                w.error = "NO FREE FILE NAME FOR " + base;
                return w;
            }
        }

        // The audio, interleaved, a block at a time.
        w.error = write_atomically(w.audio, [&](std::ofstream& f) {
            const std::vector<unsigned char> header = wav_header(channels, rate, static_cast<std::uint32_t>(frames));
            f.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
            constexpr std::int64_t chunk = 16384;
            std::vector<unsigned char> bytes(static_cast<std::size_t>(chunk) * channels * 4u);
            for (std::int64_t at = 0; at < frames && f; at += chunk) {
                const std::int64_t n = std::min(chunk, frames - at);
                unsigned char* p = bytes.data();
                for (std::int64_t i = 0; i < n; ++i) {
                    for (std::uint16_t c = 0; c < channels; ++c) {
                        const float s = sound.channel(c)[at + i];
                        std::uint32_t v = 0;
                        std::memcpy(&v, &s, sizeof v);
                        for (int b = 0; b < 4; ++b) {
                            *p++ = static_cast<unsigned char>((v >> (8 * b)) & 0xFF); // little-endian
                        }
                    }
                }
                f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(p - bytes.data()));
            }
        });
        if (!w.error.empty()) {
            return w;
        }

        const TakeMetadata m = metadata_of(take, when, w.audio.filename().string(), root);
        w.root_note = static_cast<std::uint8_t>(m.root_note);
        w.root_state = m.root_state;
        w.error = write_sidecar(w.metadata, m);
        if (!w.error.empty()) {
            fs::remove(w.audio, ec); // no audio without its sidecar
            return w;
        }
        w.ok = true;
    } catch (const std::exception& e) {
        w.ok = false;
        w.error = std::string("WRITE FAILED: ") + e.what();
    } catch (...) {
        w.ok = false;
        w.error = "WRITE FAILED";
    }
    return w;
}

TakeWrite TakeLibrary::write_root(const Entry& entry, const engine::TakeRoot& root)
{
    TakeWrite w = entry.files;
    w.kind = TakeWrite::Kind::root;
    w.ok = false;
    w.error.clear();
    try {
        std::optional<TakeMetadata> m = read_take_metadata(w.metadata);
        if (!m) {
            w.error = "CANNOT READ " + w.metadata.filename().string();
            return w;
        }
        set_root(*m, root);
        w.root_note = static_cast<std::uint8_t>(m->root_note);
        w.root_state = m->root_state;
        w.error = write_sidecar(w.metadata, *m);
        w.ok = w.error.empty();
    } catch (const std::exception& e) {
        w.error = std::string("WRITE FAILED: ") + e.what();
    } catch (...) {
        w.error = "WRITE FAILED";
    }
    return w;
}

// ---- Reading the sidecar ----------------------------------------------------

std::optional<TakeMetadata> read_take_metadata(const fs::path& sidecar)
{
    std::ifstream file(sidecar, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return detail::take_metadata_from_json(
        juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size()))));
}

std::optional<TakeMetadata> detail::take_metadata_from_json(const juce::var& v)
{
    if (!v.isObject() || v["format"].toString() != "pun.ktu.red.3 take") {
        return std::nullopt;
    }
    const auto str = [](const juce::var& x) { return x.toString().toStdString(); };
    TakeMetadata m;
    m.version = static_cast<int>(v["version"]);
    m.audio = str(v["audio"]);
    m.kept_at = str(v["kept_at"]);
    m.kept_at_unix_ms = static_cast<std::int64_t>(static_cast<juce::int64>(v["kept_at_unix_ms"]));
    m.track = static_cast<std::uint32_t>(static_cast<int>(v["track"]));
    m.bars = static_cast<double>(v["bars"]);
    m.take_bars = static_cast<std::uint32_t>(static_cast<int>(v["take_bars"]));
    m.tempo_bpm = static_cast<double>(v["tempo_bpm"]);
    m.beats_per_bar = static_cast<std::uint32_t>(static_cast<int>(v["beats_per_bar"]));
    m.at_press = static_cast<bool>(v["at_press"]);
    m.sample_rate = static_cast<double>(v["sample_rate"]);
    m.channels = static_cast<std::uint32_t>(static_cast<int>(v["channels"]));
    m.frames = static_cast<std::int64_t>(static_cast<juce::int64>(v["frames"]));
    m.seconds = static_cast<double>(v["seconds"]);
    m.padded_frames = static_cast<std::int64_t>(static_cast<juce::int64>(v["padded_frames"]));
    const juce::var root = v["root"];
    m.root_state = str(root["state"]);
    m.root_note = static_cast<int>(root["note"]);
    m.root_name = str(root["name"]);
    m.root_cents = static_cast<double>(root["cents"]);
    return m;
}

} // namespace pun::platform
