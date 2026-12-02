// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/pack_file.hpp>

#include "sound_zip.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* pack_json_name = "pack.json";
constexpr int json_compression = 6; // pack.json deflated; the sounds stored (0)
constexpr std::size_t pack_json_bytes_max = std::size_t{1} << 20;
// A deflated sound is read into memory first: at most this much.
constexpr std::int64_t deflated_sound_bytes_max = std::int64_t{1} << 30;

juce::File to_juce(const fs::path& path) { return juce::File(juce::String(path.wstring().c_str())); }

juce::String str(std::string_view s) { return juce::String::fromUTF8(s.data(), static_cast<int>(s.size())); }

std::string upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
    return s;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return s;
}

PackReadResult failed(std::string_view reason, std::string detail = {})
{
    PackReadResult r;
    r.reason = std::string(reason);
    r.detail = std::move(detail);
    return r;
}

PackSoundRead failed_sound(std::string_view reason, std::string name, std::string detail = {})
{
    PackSoundRead r;
    r.reason = std::string(reason);
    r.name = std::move(name);
    r.detail = std::move(detail);
    return r;
}

// The entry's name without folders or the extension, upper case.
std::string name_of_file(const std::string& file)
{
    std::string stem = file;
    if (const auto slash = stem.find_last_of("/\\"); slash != std::string::npos) {
        stem = stem.substr(slash + 1);
    }
    if (const auto dot = stem.find_last_of('.'); dot != std::string::npos && dot > 0) {
        stem = stem.substr(0, dot);
    }
    return upper(stem);
}

bool is_number(const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

// "version" as text: a string as written; a whole number as its digits.
std::optional<std::string> version_text(const juce::var& v)
{
    if (v.isString()) {
        return v.toString().toStdString();
    }
    if (is_number(v)) {
        const double d = static_cast<double>(v);
        if (d >= 0.0 && d < 1.0e9 && d == std::floor(d)) {
            return std::to_string(static_cast<std::int64_t>(d));
        }
    }
    return std::nullopt;
}

// Opens `path` as a zip ("PK" first); the reason when it can't.
std::string_view open_zip(const fs::path& path, std::unique_ptr<juce::ZipFile>& zip)
{
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return pack_reason::not_found;
    }
    const juce::File file = to_juce(path);
    {
        juce::FileInputStream in(file);
        char magic[2] = {};
        if (!in.openedOk() || in.read(magic, 2) != 2 || magic[0] != 'P' || magic[1] != 'K') {
            return pack_reason::not_a_pack;
        }
    }
    zip = std::make_unique<juce::ZipFile>(file);
    if (zip->getNumEntries() == 0) {
        return pack_reason::not_a_pack;
    }
    return {};
}

PackReadResult read_open(juce::ZipFile& zip)
{
    const auto* entry = zip.getEntry(pack_json_name);
    if (entry == nullptr) {
        return failed(pack_reason::not_a_pack, "NO PACK.JSON");
    }
    std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(*entry));
    if (stream == nullptr) {
        return failed(pack_reason::broken_pack_json);
    }
    juce::MemoryBlock bytes;
    if (stream->readIntoMemoryBlock(bytes, static_cast<juce::pointer_sized_int>(pack_json_bytes_max + 1)) >
        pack_json_bytes_max) {
        return failed(pack_reason::broken_pack_json, "TOO BIG");
    }
    PackReadResult r = PackFile::from_json(std::string_view(static_cast<const char*>(bytes.getData()), bytes.getSize()));
    if (!r) {
        return r;
    }
    for (const PackSound& s : r.pack->sounds) {
        if (zip.getEntry(str(s.file)) == nullptr) {
            return failed(pack_reason::missing_sound, s.name);
        }
    }
    return r;
}

// One sound from an open pack.
PackSoundRead read_sound_open(juce::ZipFile& zip, const PackSound& sound)
{
    const auto* entry = sound.file.empty() ? nullptr : zip.getEntry(str(sound.file));
    if (entry == nullptr) {
        return failed_sound(pack_reason::missing_sound, sound.name);
    }
    std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(*entry));
    if (stream == nullptr) {
        return failed_sound(pack_reason::bad_sound, sound.name, std::string(set_reason::not_a_zip));
    }
    // A stored entry is read in place (it seeks for free); a deflated one
    // comes back buffered (ZipFile wraps its inflater in a
    // BufferedInputStream), and seeking back in it inflates again from the
    // start: it is read into memory once instead.
    juce::MemoryBlock bytes;
    if (dynamic_cast<juce::BufferedInputStream*>(stream.get()) != nullptr) {
        if (entry->uncompressedSize < 0 || entry->uncompressedSize > deflated_sound_bytes_max) {
            return failed_sound(pack_reason::bad_sound, sound.name, std::string(set_reason::not_a_zip));
        }
        stream->readIntoMemoryBlock(bytes, static_cast<juce::pointer_sized_int>(entry->uncompressedSize));
        stream = std::make_unique<juce::MemoryInputStream>(bytes, false);
    }
    SetReadResult r = detail::read_sound_from(std::move(stream));
    if (!r.state) {
        if (r.reason == set_reason::newer_version) {
            return failed_sound(pack_reason::newer_version, sound.name, r.reason);
        }
        return failed_sound(pack_reason::bad_sound, sound.name, r.reason);
    }
    if (r.state->tracks.empty()) {
        return failed_sound(pack_reason::bad_sound, sound.name, "NO SOUND");
    }
    PackSoundRead out;
    out.state = std::move(r.state);
    out.name = sound.name;
    return out;
}

std::string sound_detail(const PackSoundRead& r)
{
    return r.detail.empty() ? r.name : r.name + ": " + r.detail;
}

// The version's whole numbers; empty when it isn't a version.
std::vector<std::uint32_t> version_parts(std::string_view v)
{
    std::vector<std::uint32_t> parts;
    if (v.empty() || v.size() > 64) {
        return {};
    }
    std::uint64_t n = 0;
    std::size_t digits = 0;
    for (std::size_t i = 0; i <= v.size(); ++i) {
        if (i == v.size() || v[i] == '.') {
            if (digits == 0) {
                return {};
            }
            parts.push_back(static_cast<std::uint32_t>(n));
            n = 0;
            digits = 0;
        } else if (v[i] >= '0' && v[i] <= '9') {
            if (++digits > 9) {
                return {};
            }
            n = n * 10 + static_cast<std::uint64_t>(v[i] - '0');
        } else {
            return {};
        }
    }
    return parts;
}

// Every .punk3pack in `folder` that reads.
std::vector<InstalledPack> every_pack(const fs::path& folder)
{
    std::vector<InstalledPack> out;
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        return out;
    }
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_regular_file(ec2)) {
            continue;
        }
        const auto ext = lower(it->path().extension().string());
        if (ext != PackFile::extension) {
            continue;
        }
        auto r = PackFile::read(it->path());
        if (r) {
            out.push_back({it->path(), std::move(*r.pack)});
        }
    }
    std::sort(out.begin(), out.end(), [](const InstalledPack& a, const InstalledPack& b) { return a.path < b.path; });
    return out;
}

bool same_pack(const PackInfo& a, const PackInfo& b) { return upper(a.name) == upper(b.name); }

} // namespace

// ---- pack.json -----------------------------------------------------------------

std::string PackFile::to_json(const PackInfo& info)
{
    auto* root = new juce::DynamicObject();
    const juce::var keep(root);
    root->setProperty("format", pack_format);
    root->setProperty("app", "pun.ktu.red.3");
    root->setProperty("name", str(info.name));
    root->setProperty("version", str(info.version));
    if (!info.credits.empty()) {
        root->setProperty("credits", str(info.credits));
    }
    if (const auto licensed_to = clean_licensed_to(info.licensed_to); !licensed_to.empty()) {
        root->setProperty("licensed_to", str(licensed_to)); // issue #253
    }
    juce::Array<juce::var> sounds;
    for (const PackSound& s : info.sounds) {
        auto* o = new juce::DynamicObject();
        const juce::var v(o);
        if (!s.name.empty()) {
            o->setProperty("name", str(s.name));
        }
        o->setProperty("file", str(s.file));
        o->setProperty("group", str(s.group));
        sounds.add(v);
    }
    root->setProperty("sounds", sounds);
    return juce::JSON::toString(keep, false).toStdString() + "\n";
}

std::string PackFile::clean_licensed_to(std::string_view text)
{
    juce::String s = str(text);
    juce::String out;
    out.preallocateBytes(s.getNumBytesAsUTF8());
    for (auto p = s.getCharPointer(); !p.isEmpty(); ++p) {
        const juce::juce_wchar c = *p;
        out += (c < 0x20 || c == 0x7f) ? juce::juce_wchar(' ') : c; // a line break is a space
    }
    out = out.trim();
    if (out.length() > static_cast<int>(pack_licensed_to_max)) {
        out = out.substring(0, static_cast<int>(pack_licensed_to_max)).trimEnd(); // whole characters
    }
    return out.toStdString();
}

PackReadResult PackFile::from_json(std::string_view json)
{
    try {
        juce::var root;
        if (!detail::parse_json_text(json, root) || !root.isObject()) {
            return failed(pack_reason::broken_pack_json);
        }
        const juce::var& format = root["format"];
        if (!is_number(format)) {
            return failed(pack_reason::broken_pack_json, "NO FORMAT");
        }
        const double f = static_cast<double>(format);
        if (f > static_cast<double>(pack_format)) {
            return failed(pack_reason::newer_version);
        }
        if (!(f >= 1.0)) {
            return failed(pack_reason::broken_pack_json, "NO FORMAT");
        }
        PackInfo info;
        const juce::var& name = root["name"];
        if (!name.isString() || name.toString().trim().isEmpty()) {
            return failed(pack_reason::broken_pack_json, "NO NAME");
        }
        info.name = name.toString().trim().toStdString();
        const auto version = version_text(root["version"]);
        if (!version || !valid_version(*version)) {
            return failed(pack_reason::broken_pack_json, "NO VERSION");
        }
        info.version = *version;
        if (root["credits"].isString()) {
            info.credits = root["credits"].toString().toStdString();
        }
        // Issue #253: the buyer's name, as written (no check of any kind);
        // anything but text is no name.
        if (root["licensed_to"].isString()) {
            info.licensed_to = clean_licensed_to(root["licensed_to"].toString().toStdString());
        }
        const auto* list = root["sounds"].getArray();
        if (list == nullptr || list->isEmpty()) {
            return failed(pack_reason::broken_pack_json, "NO SOUNDS");
        }
        if (static_cast<std::size_t>(list->size()) > pack_sounds_max) {
            return failed(pack_reason::broken_pack_json, "TOO MANY SOUNDS");
        }
        for (const auto& s : *list) {
            if (!s.isObject() || !s["file"].isString() || s["file"].toString().isEmpty() || !s["group"].isString()) {
                return failed(pack_reason::broken_pack_json, "A SOUND WITHOUT FILE OR GROUP");
            }
            PackSound sound;
            sound.file = s["file"].toString().toStdString();
            sound.group = lower(s["group"].toString().trim().toStdString());
            if (s["name"].isString() && s["name"].toString().trim().isNotEmpty()) {
                sound.name = s["name"].toString().trim().toStdString();
            } else {
                sound.name = name_of_file(sound.file);
            }
            info.sounds.push_back(std::move(sound));
        }
        PackReadResult r;
        r.pack = std::move(info);
        return r;
    } catch (...) {
        return failed(pack_reason::broken_pack_json);
    }
}

bool PackFile::valid_version(std::string_view version) noexcept
{
    try {
        return !version_parts(version).empty();
    } catch (...) {
        return false;
    }
}

int PackFile::compare_versions(std::string_view a, std::string_view b) noexcept
{
    try {
        const auto x = version_parts(a);
        const auto y = version_parts(b);
        for (std::size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
            const std::uint32_t p = i < x.size() ? x[i] : 0u;
            const std::uint32_t q = i < y.size() ? y[i] : 0u;
            if (p != q) {
                return p < q ? -1 : 1;
            }
        }
        return 0;
    } catch (...) {
        return 0;
    }
}

std::string PackFile::installed_file_name(const PackInfo& info)
{
    std::string out;
    for (const char c : lower(info.name + "-" + info.version)) {
        const bool keep = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out += keep ? c : '-';
    }
    return out + std::string(extension);
}

// ---- reading ---------------------------------------------------------------------

PackReadResult PackFile::read(const fs::path& path)
{
    try {
        std::unique_ptr<juce::ZipFile> zip;
        if (const auto reason = open_zip(path, zip); !reason.empty()) {
            return failed(reason);
        }
        return read_open(*zip);
    } catch (...) {
        return failed(pack_reason::not_a_pack);
    }
}

PackSoundRead PackFile::read_sound(const fs::path& path, const PackSound& sound)
{
    try {
        std::unique_ptr<juce::ZipFile> zip;
        if (const auto reason = open_zip(path, zip); !reason.empty()) {
            return failed_sound(reason, sound.name);
        }
        return read_sound_open(*zip, sound);
    } catch (...) {
        return failed_sound(pack_reason::bad_sound, sound.name);
    }
}

PackReadResult PackFile::check(const fs::path& path, const PackProgress& progress)
{
    try {
        std::unique_ptr<juce::ZipFile> zip;
        if (const auto reason = open_zip(path, zip); !reason.empty()) {
            return failed(reason);
        }
        PackReadResult r = read_open(*zip);
        if (!r) {
            return r;
        }
        const auto& sounds = r.pack->sounds;
        for (std::size_t i = 0; i < sounds.size(); ++i) {
            {
                const PackSoundRead s = read_sound_open(*zip, sounds[i]); // decoded, then let go
                if (!s) {
                    return failed(s.reason, sound_detail(s));
                }
            }
            if (progress) {
                progress(i + 1, sounds.size());
            }
        }
        return r;
    } catch (...) {
        return failed(pack_reason::not_a_pack);
    }
}

// ---- writing ---------------------------------------------------------------------

SetWriteResult PackFile::write(const fs::path& path, const PackInfo& info, const std::vector<fs::path>& sources,
                               const std::vector<PackTextEntry>& extras)
{
    SetWriteResult r;
    try {
        if (sources.size() != info.sounds.size()) {
            r.reason = std::string(pack_reason::cant_write);
            return r;
        }
        std::error_code ec;
        if (path.has_parent_path()) {
            fs::create_directories(path.parent_path(), ec);
            if (ec) {
                r.reason = std::string(pack_reason::cant_make_folder);
                return r;
            }
        }
        juce::ZipFile::Builder zip;
        const std::string json = to_json(info);
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), json_compression,
                     pack_json_name, juce::Time::getCurrentTime());
        for (std::size_t i = 0; i < sources.size(); ++i) {
            if (!fs::is_regular_file(sources[i], ec)) {
                r.reason = std::string(pack_reason::cant_write);
                return r;
            }
            zip.addFile(to_juce(sources[i]), 0, str(info.sounds[i].file)); // stored
        }
        for (const auto& extra : extras) {
            if (extra.name.empty() || extra.name == pack_json_name) {
                r.reason = std::string(pack_reason::cant_write);
                return r;
            }
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(extra.text.data(), extra.text.size(), true),
                         json_compression, str(extra.name), juce::Time::getCurrentTime());
        }
        fs::path tmp = path;
        tmp += ".tmp";
        bool written = false;
        {
            juce::FileOutputStream out(to_juce(tmp));
            if (out.openedOk() && out.setPosition(0) && out.truncate().wasOk()) {
                written = zip.writeToStream(out, nullptr);
                out.flush();
                written = written && out.getStatus().wasOk();
            }
        }
        if (written) {
            fs::rename(tmp, path, ec);
            written = !ec;
        }
        if (!written) {
            fs::remove(tmp, ec);
            r.reason = std::string(pack_reason::cant_write);
            return r;
        }
        r.ok = true;
        return r;
    } catch (...) {
        r.reason = std::string(pack_reason::cant_write);
        return r;
    }
}

// ---- the packs folder --------------------------------------------------------------

std::vector<InstalledPack> installed_packs(const fs::path& folder)
{
    try {
        std::vector<InstalledPack> all = every_pack(folder);
        std::vector<InstalledPack> out;
        for (auto& p : all) {
            auto same = std::find_if(out.begin(), out.end(),
                                     [&](const InstalledPack& q) { return same_pack(p.info, q.info); });
            if (same == out.end()) {
                out.push_back(std::move(p));
            } else if (PackFile::compare_versions(p.info.version, same->info.version) > 0) {
                *same = std::move(p);
            }
        }
        std::sort(out.begin(), out.end(), [](const InstalledPack& a, const InstalledPack& b) {
            return upper(a.info.name) < upper(b.info.name);
        });
        return out;
    } catch (...) {
        return {};
    }
}

PackInstallResult install_pack(const fs::path& pack, const fs::path& folder, const PackProgress& progress)
{
    PackInstallResult r;
    try {
        const PackReadResult checked = PackFile::check(pack, progress);
        if (!checked) {
            r.reason = checked.reason;
            r.detail = checked.detail;
            return r;
        }
        const PackInfo& info = *checked.pack;
        const fs::path target = folder / PackFile::installed_file_name(info); // ASCII

        std::vector<InstalledPack> same;
        for (auto& p : every_pack(folder)) {
            if (same_pack(p.info, info)) {
                if (PackFile::compare_versions(p.info.version, info.version) > 0) {
                    r.reason = std::string(pack_reason::newer_installed);
                    r.detail = p.info.version;
                    return r;
                }
                same.push_back(std::move(p));
            }
        }

        std::error_code ec;
        const bool already_there = fs::exists(target, ec) && fs::equivalent(pack, target, ec);
        if (!already_there) {
            fs::create_directories(folder, ec);
            if (ec || !fs::is_directory(folder, ec)) {
                r.reason = std::string(pack_reason::cant_make_folder);
                return r;
            }
            fs::path tmp = target;
            tmp += ".tmp";
            fs::copy_file(pack, tmp, fs::copy_options::overwrite_existing, ec);
            std::error_code e1;
            std::error_code e2;
            bool copied = !ec && fs::file_size(tmp, e1) == fs::file_size(pack, e2) && !e1 && !e2;
            if (copied) {
                fs::rename(tmp, target, ec);
                copied = !ec;
            }
            if (!copied) {
                std::error_code ignore;
                fs::remove(tmp, ignore);
                r.reason = std::string(pack_reason::cant_write);
                return r;
            }
        }
        // The older copies (and the same version under another file name).
        for (const auto& p : same) {
            std::error_code e;
            if (fs::equivalent(p.path, target, e)) {
                continue;
            }
            if (fs::remove(p.path, e)) {
                r.replaced.push_back(p.path);
            }
        }
        r.ok = true;
        r.installed = InstalledPack{target, info};
        return r;
    } catch (...) {
        r.reason = std::string(pack_reason::cant_write);
        return r;
    }
}

fs::path default_packs_folder()
{
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                         .getChildFile("pun.ktu.red.3")
                         .getChildFile("packs");
    return fs::path(dir.getFullPathName().toWideCharPointer());
}

} // namespace pun::platform
