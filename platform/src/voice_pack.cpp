// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/voice_pack.hpp>

#include "sound_zip.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* pack_json_name = "pack.json";
constexpr int text_compression = 6; // pack.json, configs, texts deflated; the models stored (0)
constexpr std::int64_t json_bytes_max = std::int64_t{1} << 20;
constexpr std::int64_t config_bytes_max = std::int64_t{4} << 20;
constexpr std::uint64_t model_field_max = 32; // ModelProto's fields are 1-26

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

VoicePackReadResult failed(std::string_view reason, std::string detail = {})
{
    VoicePackReadResult r;
    r.reason = std::string(reason);
    r.detail = std::move(detail);
    return r;
}

bool is_number(const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

// A file name of its own: no folders, nothing hidden, no control characters.
bool plain_name(std::string_view name)
{
    if (name.empty() || name.size() > 200 || name.front() == '.' || name.back() == ' ') {
        return false;
    }
    return std::none_of(name.begin(), name.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20 || u == 0x7f || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
               c == '<' || c == '>' || c == '|';
    });
}

// A data folder's name (issue #395): lower case a-z, 0-9, '.', '_', '-', not
// hidden, not one of the install's own (.tmp, .old).
bool data_folder_name(std::string_view name)
{
    if (name.empty() || name.size() > 64 || name.front() == '.' || name.ends_with(".tmp") || name.ends_with(".old")) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}

// A data folder's file in the zip: "<folder>/<plain name>"; the name, or empty.
std::string data_entry_name(std::string_view entry, std::string_view folder)
{
    if (entry.size() <= folder.size() + 1 || !entry.starts_with(folder) || entry[folder.size()] != '/') {
        return {};
    }
    const std::string_view name = entry.substr(folder.size() + 1);
    return plain_name(name) ? std::string(name) : std::string();
}

// "version" as text, as the instruments pack reads it.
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

// An entry's text, at most `max` bytes; nullopt when it can't be read or is bigger.
std::optional<std::string> entry_text(juce::ZipFile& zip, const juce::ZipFile::ZipEntry& entry, std::int64_t max)
{
    if (entry.uncompressedSize > max) {
        return std::nullopt;
    }
    std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(entry));
    if (stream == nullptr) {
        return std::nullopt;
    }
    juce::MemoryBlock bytes;
    if (stream->readIntoMemoryBlock(bytes, static_cast<juce::pointer_sized_int>(max + 1)) >
        static_cast<std::size_t>(max)) {
        return std::nullopt;
    }
    return std::string(static_cast<const char*>(bytes.getData()), bytes.getSize());
}

// The JSON text of pack.json, from an open zip; empty with `r` failed when not.
VoicePackReadResult read_open(juce::ZipFile& zip)
{
    const auto* entry = zip.getEntry(pack_json_name);
    if (entry == nullptr) {
        return failed(pack_reason::not_a_pack, "NO PACK.JSON");
    }
    const auto json = entry_text(zip, *entry, json_bytes_max);
    if (!json) {
        return failed(pack_reason::broken_pack_json, "TOO BIG");
    }
    VoicePackReadResult r = VoicePack::from_json(*json);
    if (!r) {
        return r;
    }
    for (const PackVoice& v : r.pack->voices) {
        for (const std::string& file : {v.model, v.config(), v.licence_file}) {
            if (!file.empty() && zip.getEntry(str(file)) == nullptr) {
                return failed(voice_pack_reason::missing_voice, upper(file));
            }
        }
    }
    for (const PackData& d : r.pack->data) {
        if (!d.licence_file.empty() && zip.getEntry(str(d.licence_file)) == nullptr) {
            return failed(voice_pack_reason::missing_voice, upper(d.licence_file));
        }
        bool files = false;
        for (int i = 0; i < zip.getNumEntries() && !files; ++i) {
            files = !data_entry_name(zip.getEntry(i)->filename.toStdString(), d.folder).empty();
        }
        if (!files) {
            return failed(voice_pack_reason::missing_voice, upper(d.folder) + "/");
        }
    }
    return r;
}

// ONNX's ModelProto at its top level, read field by field from `in` (`size`
// bytes): each field's length inside what is left, an ir_version and a graph
// among them. Empty when it reads; else what is wrong.
std::string walk_model(juce::InputStream& in, std::int64_t size)
{
    if (size <= 0) {
        return "EMPTY";
    }
    if (static_cast<std::uint64_t>(size) > voice_model_bytes_max) {
        return "TOO BIG";
    }
    std::int64_t pos = 0;
    const auto varint = [&](std::uint64_t& v) {
        v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (pos >= size) {
                return false;
            }
            unsigned char b = 0;
            if (in.read(&b, 1) != 1) {
                return false;
            }
            ++pos;
            v |= static_cast<std::uint64_t>(b & 0x7f) << shift;
            if ((b & 0x80) == 0) {
                return true;
            }
        }
        return false;
    };
    const auto skip = [&](std::uint64_t n) {
        if (n > static_cast<std::uint64_t>(size - pos)) {
            return false;
        }
        pos += static_cast<std::int64_t>(n);
        return in.setPosition(pos) && in.getPosition() == pos;
    };
    bool ir_version = false;
    bool graph = false;
    while (pos < size) {
        std::uint64_t key = 0;
        if (!varint(key)) {
            return "CUT SHORT";
        }
        const std::uint64_t field = key >> 3;
        if (field == 0 || field > model_field_max) {
            return "NOT AN ONNX MODEL";
        }
        std::uint64_t value = 0;
        switch (key & 7) {
        case 0:
            if (!varint(value)) {
                return "CUT SHORT";
            }
            ir_version = ir_version || field == 1;
            break;
        case 1:
            if (!skip(8)) {
                return "CUT SHORT";
            }
            break;
        case 2:
            if (!varint(value) || !skip(value)) {
                return "CUT SHORT";
            }
            graph = graph || field == 7;
            break;
        case 5:
            if (!skip(4)) {
                return "CUT SHORT";
            }
            break;
        default: return "NOT AN ONNX MODEL";
        }
    }
    if (!ir_version || !graph) {
        return "NOT AN ONNX MODEL";
    }
    return {};
}

// One voice of an open pack: its config, then its model. Empty when both read.
std::string check_voice(juce::ZipFile& zip, const PackVoice& v)
{
    const auto* config = zip.getEntry(str(v.config()));
    const auto* model = zip.getEntry(str(v.model));
    if (config == nullptr || model == nullptr) {
        return upper(config == nullptr ? v.config() : v.model) + ": MISSING";
    }
    const auto json = entry_text(zip, *config, config_bytes_max);
    if (!json) {
        return upper(v.config()) + ": TOO BIG";
    }
    if (auto problem = VoicePack::config_problem(*json, v.language); !problem.empty()) {
        return upper(v.config()) + ": " + problem;
    }
    std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(*model));
    if (stream == nullptr) {
        return upper(v.model) + ": NOT AN ONNX MODEL";
    }
    if (auto problem = walk_model(*stream, model->uncompressedSize); !problem.empty()) {
        return upper(v.model) + ": " + problem;
    }
    return {};
}

bool same_name(const VoicePackInfo& a, const VoicePackInfo& b) { return upper(a.name) == upper(b.name); }

// An entry written to `file`, whole; false when it isn't.
bool extract(juce::ZipFile& zip, const juce::ZipFile::ZipEntry& entry, const juce::File& file)
{
    std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(entry));
    if (in == nullptr) {
        return false;
    }
    std::int64_t written = 0;
    {
        juce::FileOutputStream out(file);
        if (!out.openedOk() || !out.setPosition(0) || !out.truncate().wasOk()) {
            return false;
        }
        written = out.writeFromInputStream(*in, -1);
        out.flush();
        if (!out.getStatus().wasOk()) {
            return false;
        }
    }
    return written == entry.uncompressedSize && file.getSize() == entry.uncompressedSize;
}

void remove_quietly(const fs::path& path)
{
    std::error_code ec;
    fs::remove_all(path, ec);
}

} // namespace

// ---- licence status --------------------------------------------------------------

namespace {

constexpr std::array<std::pair<VoiceLicenceStatus, std::string_view>, 6> status_names{{
    {VoiceLicenceStatus::free, "FREE"},
    {VoiceLicenceStatus::credit, "CREDIT"},
    {VoiceLicenceStatus::non_commercial, "NC"},
    {VoiceLicenceStatus::research, "RESEARCH"},
    {VoiceLicenceStatus::unknown, "UNKNOWN"},
    {VoiceLicenceStatus::reserved, "RESERVED"},
}};

bool same_text(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
        if (low(a[i]) != low(b[i])) {
            return false;
        }
    }
    return true;
}

bool starts_with_text(std::string_view text, std::string_view prefix) noexcept
{
    return text.size() >= prefix.size() && same_text(text.substr(0, prefix.size()), prefix);
}

bool has_part(std::string_view text, std::string_view part) noexcept
{
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = start;
        while (end < text.size() && text[end] != '-' && text[end] != ' ' && text[end] != '_' && text[end] != '.') {
            ++end;
        }
        if (same_text(text.substr(start, end - start), part)) {
            return true;
        }
        start = end + 1;
    }
    return false;
}

} // namespace

std::string_view voice_licence_status_name(VoiceLicenceStatus status) noexcept
{
    for (const auto& [s, name] : status_names) {
        if (s == status) {
            return name;
        }
    }
    return "UNKNOWN";
}

std::optional<VoiceLicenceStatus> voice_licence_status_from_name(std::string_view name) noexcept
{
    for (const auto& [s, n] : status_names) {
        if (n == name) {
            return s;
        }
    }
    return std::nullopt;
}

VoiceLicenceStatus voice_licence_status(std::string_view licence) noexcept
{
    while (!licence.empty() && (licence.front() == ' ' || licence.front() == '\t')) {
        licence.remove_prefix(1);
    }
    while (!licence.empty() && (licence.back() == ' ' || licence.back() == '\t')) {
        licence.remove_suffix(1);
    }
    using S = VoiceLicenceStatus;
    if (licence.empty() || same_text(licence, "unknown") || same_text(licence, "undocumented") ||
        same_text(licence, "not-documented") || same_text(licence, "see-url") || starts_with_text(licence, "see ") ||
        licence.find("://") != std::string_view::npos) {
        return S::unknown;
    }
    if (has_part(licence, "research")) {
        return S::research;
    }
    if (same_text(licence, "all-rights-reserved") || has_part(licence, "ARR")) {
        return S::reserved;
    }
    if (has_part(licence, "NC")) {
        return S::non_commercial;
    }
    constexpr std::string_view free_ids[] = {"public-domain", "CC0-1.0", "CC0", "MIT", "Apache-2.0", "Unlicense"};
    for (const std::string_view free_id : free_ids) {
        if (same_text(licence, free_id)) {
            return S::free;
        }
    }
    constexpr std::string_view credit_prefixes[] = {"CC-BY-", "GPL-", "AGPL-", "LGPL-", "IIT-Madras", "custom-", "LicenseRef-"};
    for (const std::string_view credit : credit_prefixes) {
        if (starts_with_text(licence, credit)) {
            return S::credit;
        }
    }
    return S::unknown;
}

VoiceLicenceStatus voice_licence_status(std::string_view licence, std::string_view base_licence) noexcept
{
    const VoiceLicenceStatus own = voice_licence_status(licence);
    if (base_licence.empty()) {
        return own;
    }
    return std::max(own, voice_licence_status(base_licence));
}

// ---- pack.json -----------------------------------------------------------------

std::string VoicePack::to_json(const VoicePackInfo& info)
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
    if (const auto licensed_to = PackFile::clean_licensed_to(info.licensed_to); !licensed_to.empty()) {
        root->setProperty("licensed_to", str(licensed_to));
    }
    juce::Array<juce::var> voices;
    for (const PackVoice& v : info.voices) {
        auto* o = new juce::DynamicObject();
        const juce::var held(o);
        if (!v.name.empty()) {
            o->setProperty("name", str(v.name));
        }
        o->setProperty("model", str(v.model));
        o->setProperty("licence", str(v.licence));
        if (!v.status.empty()) {
            o->setProperty("status", str(v.status));
        }
        o->setProperty("source", str(v.source));
        if (!v.licence_file.empty()) {
            o->setProperty("licence_file", str(v.licence_file));
        }
        if (!v.language.empty()) {
            o->setProperty("language", str(v.language));
        }
        if (v.pitch > 0.0) { // issue #407: Hz, to a tenth
            o->setProperty("pitch", std::round(v.pitch * 10.0) / 10.0);
        }
        voices.add(held);
    }
    root->setProperty("voices", voices);
    if (!info.data.empty()) {
        juce::Array<juce::var> data;
        for (const PackData& d : info.data) {
            auto* o = new juce::DynamicObject();
            const juce::var held(o);
            o->setProperty("folder", str(d.folder));
            o->setProperty("licence", str(d.licence));
            o->setProperty("source", str(d.source));
            if (!d.licence_file.empty()) {
                o->setProperty("licence_file", str(d.licence_file));
            }
            data.add(held);
        }
        root->setProperty("data", data);
    }
    return juce::JSON::toString(keep, false).toStdString() + "\n";
}

VoicePackReadResult VoicePack::from_json(std::string_view json)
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
        VoicePackInfo info;
        const juce::var& name = root["name"];
        if (!name.isString() || name.toString().trim().isEmpty()) {
            return failed(pack_reason::broken_pack_json, "NO NAME");
        }
        info.name = name.toString().trim().toStdString();
        const auto version = version_text(root["version"]);
        if (!version || !PackFile::valid_version(*version)) {
            return failed(pack_reason::broken_pack_json, "NO VERSION");
        }
        info.version = *version;
        if (root["credits"].isString()) {
            info.credits = root["credits"].toString().toStdString();
        }
        if (root["licensed_to"].isString()) {
            info.licensed_to = PackFile::clean_licensed_to(root["licensed_to"].toString().toStdString());
        }
        const auto* list = root["voices"].getArray();
        if (list == nullptr || list->isEmpty()) {
            return failed(pack_reason::broken_pack_json, "NO VOICES");
        }
        if (static_cast<std::size_t>(list->size()) > voice_pack_voices_max) {
            return failed(pack_reason::broken_pack_json, "TOO MANY VOICES");
        }
        for (const auto& item : *list) {
            const auto text = [&item](const char* key) {
                return item.isObject() && item[key].isString() ? item[key].toString().trim().toStdString()
                                                               : std::string();
            };
            PackVoice v;
            v.name = text("name");
            v.model = text("model");
            v.licence = text("licence");
            v.source = text("source");
            v.licence_file = text("licence_file");
            v.status = text("status");
            v.language = text("language");
            // Issue #407: its speaking pitch, Hz; one out of reason (or not a
            // number) is left out, not an error: the voice shows no range.
            if (item.isObject() && (item["pitch"].isDouble() || item["pitch"].isInt() || item["pitch"].isInt64())) {
                const double hz = static_cast<double>(item["pitch"]);
                v.pitch = hz >= 40.0 && hz <= 1000.0 ? hz : 0.0;
            }
            if (!plain_name(v.model) || !v.model.ends_with(".onnx") || v.model.size() <= 5) {
                return failed(pack_reason::broken_pack_json, "A VOICE WITHOUT ITS MODEL");
            }
            if (v.licence.empty() || v.source.empty()) {
                return failed(pack_reason::broken_pack_json, upper(v.model) + ": NO LICENCE OR SOURCE");
            }
            if (!v.status.empty() && !voice_licence_status_from_name(v.status)) {
                return failed(pack_reason::broken_pack_json, upper(v.model) + ": A BAD LICENCE STATUS");
            }
            if (!v.licence_file.empty() && (!plain_name(v.licence_file) || v.licence_file == pack_json_name)) {
                return failed(pack_reason::broken_pack_json, upper(v.model) + ": A BAD LICENCE FILE NAME");
            }
            if (!v.language.empty() && std::find(std::begin(voice_pack_languages), std::end(voice_pack_languages),
                                                 v.language) == std::end(voice_pack_languages)) {
                return failed(pack_reason::broken_pack_json, upper(v.model) + ": A LANGUAGE NOT HERE");
            }
            const bool twice = std::any_of(info.voices.begin(), info.voices.end(),
                                           [&v](const PackVoice& w) { return lower(w.model) == lower(v.model); });
            if (twice) {
                return failed(pack_reason::broken_pack_json, upper(v.model) + ": LISTED TWICE");
            }
            info.voices.push_back(std::move(v));
        }
        // Data folders (issue #395), optional.
        if (const juce::var& data = root["data"]; !data.isVoid()) {
            const auto* items = data.getArray();
            if (items == nullptr) {
                return failed(pack_reason::broken_pack_json, "A BAD DATA LIST");
            }
            if (static_cast<std::size_t>(items->size()) > voice_pack_data_max) {
                return failed(pack_reason::broken_pack_json, "TOO MANY DATA FOLDERS");
            }
            for (const auto& item : *items) {
                const auto text = [&item](const char* key) {
                    return item.isObject() && item[key].isString() ? item[key].toString().trim().toStdString()
                                                                   : std::string();
                };
                PackData d;
                d.folder = text("folder");
                d.licence = text("licence");
                d.source = text("source");
                d.licence_file = text("licence_file");
                if (!data_folder_name(d.folder) || d.folder == VoicePack::installed_folder_name(info)) {
                    return failed(pack_reason::broken_pack_json, "A BAD DATA FOLDER NAME");
                }
                if (d.licence.empty() || d.source.empty()) {
                    return failed(pack_reason::broken_pack_json, upper(d.folder) + ": NO LICENCE OR SOURCE");
                }
                if (!d.licence_file.empty() && (!plain_name(d.licence_file) || d.licence_file == pack_json_name)) {
                    return failed(pack_reason::broken_pack_json, upper(d.folder) + ": A BAD LICENCE FILE NAME");
                }
                const bool twice = std::any_of(info.data.begin(), info.data.end(),
                                               [&d](const PackData& e) { return e.folder == d.folder; });
                if (twice) {
                    return failed(pack_reason::broken_pack_json, upper(d.folder) + ": LISTED TWICE");
                }
                info.data.push_back(std::move(d));
            }
        }
        VoicePackReadResult r;
        r.pack = std::move(info);
        return r;
    } catch (...) {
        return failed(pack_reason::broken_pack_json);
    }
}

std::string VoicePack::installed_folder_name(const VoicePackInfo& info)
{
    std::string out;
    for (const char c : lower(info.name)) {
        const bool keep = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out += keep ? c : '-';
    }
    if (out.empty() || out.front() == '.') {
        out.insert(out.begin(), 'v');
    }
    return out;
}

std::string VoicePack::model_problem(std::string_view bytes)
{
    try {
        juce::MemoryInputStream in(bytes.data(), bytes.size(), false);
        return walk_model(in, static_cast<std::int64_t>(bytes.size()));
    } catch (...) {
        return "NOT AN ONNX MODEL";
    }
}

std::string VoicePack::config_problem(std::string_view json, std::string_view language)
{
    try {
        juce::var root;
        if (!detail::parse_json_text(json, root) || !root.isObject()) {
            return "NOT JSON";
        }
        const juce::var& rate = root["audio"]["sample_rate"];
        if (!is_number(rate) || !(static_cast<double>(rate) >= 8000.0 && static_cast<double>(rate) <= 96000.0)) {
            return "NO SAMPLE RATE";
        }
        // eSpeak NG's phonemes, or Japanese (issue #396, ADR 0417): upstream
        // Piper's OpenJTalk voices; and piper-plus's, speaking one of the
        // languages here (issue #398, ADR 0418), the pack's if it names one.
        if (const juce::var& type = root["phoneme_type"]; !type.isVoid()) {
            const juce::String t = type.isString() ? type.toString() : juce::String();
            if (t == "multilingual" || (t == "bilingual" && root.hasProperty("language_id_map"))) {
                const juce::var& map = root["language_id_map"];
                const auto speaks = [&map](std::string_view code) {
                    return is_number(map[juce::Identifier(str(code))]);
                };
                if (!language.empty() && !speaks(language)) {
                    return "NO " + upper(std::string(language)) + " IN ITS LANGUAGES";
                }
                if (std::none_of(std::begin(voice_pack_languages), std::end(voice_pack_languages), speaks)) {
                    return "NO LANGUAGE OF ITS HERE";
                }
            } else if (t != "espeak" && t != "japanese" && t != "bilingual") {
                return "PHONEMES OF ANOTHER KIND";
            }
        }
        const juce::var& map = root["phoneme_id_map"];
        if (!map.isObject()) {
            return "NO PHONEME ID MAP";
        }
        for (const char* needed : {"^", "_", "$"}) {
            const auto* ids = map[needed].getArray();
            if (ids == nullptr || ids->isEmpty() ||
                !std::all_of(ids->begin(), ids->end(), [](const juce::var& id) { return is_number(id); })) {
                return "NO ^ _ $ IN THE PHONEME ID MAP";
            }
        }
        return {};
    } catch (...) {
        return "NOT JSON";
    }
}

// ---- reading ---------------------------------------------------------------------

bool VoicePack::is_voice_pack(const fs::path& path)
{
    try {
        std::unique_ptr<juce::ZipFile> zip;
        if (!open_zip(path, zip).empty()) {
            return false;
        }
        const auto* entry = zip->getEntry(pack_json_name);
        if (entry == nullptr) {
            return false;
        }
        const auto json = entry_text(*zip, *entry, json_bytes_max);
        juce::var root;
        return json && detail::parse_json_text(*json, root) && root.isObject() && root["voices"].isArray() &&
               !root.hasProperty("sounds");
    } catch (...) {
        return false;
    }
}

VoicePackReadResult VoicePack::read(const fs::path& path)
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

VoicePackReadResult VoicePack::check(const fs::path& path, const PackProgress& progress)
{
    try {
        std::unique_ptr<juce::ZipFile> zip;
        if (const auto reason = open_zip(path, zip); !reason.empty()) {
            return failed(reason);
        }
        VoicePackReadResult r = read_open(*zip);
        if (!r) {
            return r;
        }
        const auto& voices = r.pack->voices;
        for (std::size_t i = 0; i < voices.size(); ++i) {
            if (auto problem = check_voice(*zip, voices[i]); !problem.empty()) {
                return failed(voice_pack_reason::bad_voice, std::move(problem));
            }
            if (progress) {
                progress(i + 1, voices.size());
            }
        }
        return r;
    } catch (...) {
        return failed(pack_reason::not_a_pack);
    }
}

// ---- writing ---------------------------------------------------------------------

SetWriteResult VoicePack::write(const fs::path& path, const VoicePackInfo& info, const std::vector<fs::path>& models,
                                const std::vector<PackTextEntry>& extras, const std::vector<fs::path>& data_folders)
{
    SetWriteResult r;
    r.reason = std::string(pack_reason::cant_write);
    try {
        if (models.size() != info.voices.size() || data_folders.size() != info.data.size()) {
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
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), text_compression,
                     pack_json_name, juce::Time::getCurrentTime());
        for (std::size_t i = 0; i < models.size(); ++i) {
            fs::path config = models[i];
            config += ".json";
            if (!fs::is_regular_file(models[i], ec) || !fs::is_regular_file(config, ec)) {
                return r;
            }
            zip.addFile(to_juce(models[i]), 0, str(info.voices[i].model)); // stored
            zip.addFile(to_juce(config), text_compression, str(info.voices[i].config()));
        }
        for (const auto& extra : extras) {
            if (!plain_name(extra.name) || extra.name == pack_json_name) {
                return r;
            }
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(extra.text.data(), extra.text.size(), true),
                         text_compression, str(extra.name), juce::Time::getCurrentTime());
        }
        // Each data folder's files, by name (issue #395).
        for (std::size_t i = 0; i < data_folders.size(); ++i) {
            if (!fs::is_directory(data_folders[i], ec)) {
                return r;
            }
            std::vector<fs::path> files;
            for (fs::directory_iterator it(data_folders[i], ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code e;
                const auto name = it->path().filename().u8string();
                if (!it->is_regular_file(e) || !plain_name(std::string(name.begin(), name.end()))) {
                    return r; // a folder, or a name a pack can't carry
                }
                files.push_back(it->path());
            }
            if (ec || files.empty()) {
                return r;
            }
            std::sort(files.begin(), files.end());
            for (const auto& file : files) {
                const auto name = file.filename().u8string();
                zip.addFile(to_juce(file), text_compression,
                            str(info.data[i].folder + "/" + std::string(name.begin(), name.end())));
            }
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
            return r;
        }
        r.ok = true;
        r.reason.clear();
        return r;
    } catch (...) {
        return r;
    }
}

// ---- the voices folder -------------------------------------------------------------

std::vector<InstalledVoicePack> installed_voice_packs(const fs::path& voices_folder)
{
    std::vector<InstalledVoicePack> out;
    try {
        std::error_code ec;
        if (!fs::is_directory(voices_folder, ec)) {
            return out;
        }
        for (fs::directory_iterator it(voices_folder, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e;
            if (!it->is_directory(e) || it->path().extension() == ".tmp" || it->path().extension() == ".old") {
                continue;
            }
            const juce::File json = to_juce(it->path() / pack_json_name);
            if (!json.existsAsFile() || json.getSize() > json_bytes_max) {
                continue;
            }
            auto r = VoicePack::from_json(json.loadFileAsString().toStdString());
            if (r) {
                out.push_back({it->path(), std::move(*r.pack)});
            }
        }
        std::sort(out.begin(), out.end(), [](const InstalledVoicePack& a, const InstalledVoicePack& b) {
            return upper(a.info.name) < upper(b.info.name);
        });
    } catch (...) {
        out.clear();
    }
    return out;
}

VoicePackInstallResult install_voice_pack(const fs::path& pack, const fs::path& voices_folder,
                                          const PackProgress& progress, const DataFolderUse& data_use)
{
    VoicePackInstallResult r;
    const auto fail = [&r](std::string_view reason, std::string detail = {}) {
        r.reason = std::string(reason);
        r.detail = std::move(detail);
        return r;
    };
    try {
        const VoicePackReadResult checked = VoicePack::check(pack, progress);
        if (!checked) {
            return fail(checked.reason, checked.detail);
        }
        const VoicePackInfo& info = *checked.pack;
        const std::string name = VoicePack::installed_folder_name(info); // ASCII
        const fs::path target = voices_folder / name;

        std::vector<fs::path> same;
        for (auto& p : installed_voice_packs(voices_folder)) {
            if (same_name(p.info, info)) {
                if (PackFile::compare_versions(p.info.version, info.version) > 0) {
                    return fail(pack_reason::newer_installed, p.info.version);
                }
                same.push_back(p.folder);
            }
        }

        std::error_code ec;
        fs::create_directories(voices_folder, ec);
        if (ec || !fs::is_directory(voices_folder, ec)) {
            return fail(pack_reason::cant_make_folder);
        }
        const fs::path tmp = voices_folder / (name + ".tmp");
        const fs::path old = voices_folder / (name + ".old");
        remove_quietly(tmp);
        fs::create_directories(tmp, ec);
        if (ec) {
            return fail(pack_reason::cant_make_folder);
        }

        // Every plain entry, a model under `.part` until whole (the speech
        // library lists `.onnx` files only).
        std::unique_ptr<juce::ZipFile> zip;
        if (const auto reason = open_zip(pack, zip); !reason.empty()) {
            remove_quietly(tmp);
            return fail(reason);
        }
        const juce::File dir = to_juce(tmp);
        for (int i = 0; i < zip->getNumEntries(); ++i) {
            const auto* entry = zip->getEntry(i);
            const std::string entry_name = entry->filename.toStdString();
            if (!plain_name(entry_name)) {
                continue; // a folder, or a name not ours
            }
            const bool model = entry_name.ends_with(".onnx");
            const juce::File file = dir.getChildFile(str(model ? entry_name + ".part" : entry_name));
            if (!extract(*zip, *entry, file) ||
                (model && !file.moveFileTo(dir.getChildFile(str(entry_name))))) {
                zip.reset();
                remove_quietly(tmp);
                return fail(pack_reason::cant_write, upper(entry_name));
            }
        }
        // Each data folder into `<folder>.tmp` beside it (issue #395).
        const auto remove_data_tmps = [&]() {
            for (const PackData& d : info.data) {
                remove_quietly(voices_folder / (d.folder + ".tmp"));
            }
        };
        for (const PackData& d : info.data) {
            const fs::path data_tmp = voices_folder / (d.folder + ".tmp");
            remove_quietly(data_tmp);
            fs::create_directories(data_tmp, ec);
            if (ec) {
                zip.reset();
                remove_quietly(tmp);
                remove_data_tmps();
                return fail(pack_reason::cant_make_folder);
            }
            const juce::File data_dir = to_juce(data_tmp);
            for (int i = 0; i < zip->getNumEntries(); ++i) {
                const auto* entry = zip->getEntry(i);
                const std::string file_name = data_entry_name(entry->filename.toStdString(), d.folder);
                if (file_name.empty()) {
                    continue;
                }
                if (!extract(*zip, *entry, data_dir.getChildFile(str(file_name)))) {
                    zip.reset();
                    remove_quietly(tmp);
                    remove_data_tmps();
                    return fail(pack_reason::cant_write, upper(d.folder + "/" + file_name));
                }
            }
        }
        zip.reset();
        // Each voice's licence status and id beside its model (issue #392): what
        // SPEECH's VOICE list reads to mark it. A pack without a status: worked
        // out from the licence alone.
        for (const PackVoice& v : info.voices) {
            const std::string status =
                v.status.empty() ? std::string(voice_licence_status_name(voice_licence_status(v.licence))) : v.status;
            const juce::File file = dir.getChildFile(str(v.model + std::string(voice_licence_suffix)));
            if (!file.replaceWithText(str(status + "\n" + v.licence + "\n"), false, false, "\n")) {
                remove_quietly(tmp);
                remove_data_tmps();
                return fail(pack_reason::cant_write, upper(v.model + std::string(voice_licence_suffix)));
            }
            // The language this copy speaks (issue #398, ADR 0418).
            if (!v.language.empty()) {
                const juce::File language = dir.getChildFile(str(v.model + std::string(voice_language_suffix)));
                if (!language.replaceWithText(str(v.language + "\n"), false, false, "\n")) {
                    remove_quietly(tmp);
                    remove_data_tmps();
                    return fail(pack_reason::cant_write, upper(v.model + std::string(voice_language_suffix)));
                }
            }
        }

        // Each data folder moved in, the one there moved away; then the pack's.
        // The folders there let go of first (Windows can't move a folder whose
        // files are open), and taken again after, whatever came of it.
        class Using {
        public:
            Using(const DataFolderUse& use, bool data) : use_(use), data_(data)
            {
                if (data_ && use_.let_go) {
                    use_.let_go();
                }
            }
            ~Using()
            {
                if (data_ && use_.take_again) {
                    try {
                        use_.take_again();
                    } catch (...) {
                    }
                }
            }
            Using(const Using&) = delete;
            Using& operator=(const Using&) = delete;

        private:
            const DataFolderUse& use_;
            bool data_;
        };
        const Using using_data(data_use, !info.data.empty());
        for (const PackData& d : info.data) {
            const fs::path data_target = voices_folder / d.folder;
            const fs::path data_tmp = voices_folder / (d.folder + ".tmp");
            const fs::path data_old = voices_folder / (d.folder + ".old");
            remove_quietly(data_old);
            const bool there = fs::exists(data_target, ec);
            if (there) {
                fs::rename(data_target, data_old, ec);
                if (ec) {
                    remove_quietly(tmp);
                    remove_data_tmps();
                    return fail(pack_reason::cant_write, upper(d.folder));
                }
            }
            fs::rename(data_tmp, data_target, ec);
            if (ec) {
                if (there) {
                    std::error_code back;
                    fs::rename(data_old, data_target, back);
                }
                remove_quietly(tmp);
                remove_data_tmps();
                return fail(pack_reason::cant_write, upper(d.folder));
            }
            if (there) {
                remove_quietly(data_old);
                r.replaced.push_back(data_target);
            }
        }

        // The older copy moved away, the new one moved in.
        remove_quietly(old);
        const bool had = fs::exists(target, ec);
        if (had) {
            fs::rename(target, old, ec);
            if (ec) {
                remove_quietly(tmp);
                return fail(pack_reason::cant_write, name);
            }
        }
        fs::rename(tmp, target, ec);
        if (ec) {
            if (had) {
                std::error_code back;
                fs::rename(old, target, back);
            }
            remove_quietly(tmp);
            return fail(pack_reason::cant_write, name);
        }
        if (had) {
            remove_quietly(old);
            r.replaced.push_back(target);
        }
        for (const auto& folder : same) {
            std::error_code e;
            if (folder != target && !fs::equivalent(folder, target, e)) {
                fs::remove_all(folder, e);
                if (!e) {
                    r.replaced.push_back(folder);
                }
            }
        }
        r.ok = true;
        r.installed = InstalledVoicePack{target, info};
        return r;
    } catch (...) {
        return fail(pack_reason::cant_write);
    }
}

// ---- removing a pack (issue #426, ADR 0451) ----------------------------------------

bool move_to_trash(const fs::path& folder)
{
    const juce::File f = to_juce(folder);
    return f.exists() && f.moveToTrash() && !f.exists();
}

VoicePackRemoveResult remove_voice_pack(const fs::path& voices_folder, std::string_view name,
                                        const DataFolderUse& data_use, const MoveToTrash& trash)
{
    VoicePackRemoveResult r;
    try {
        const std::string wanted = upper(std::string(name));
        std::vector<InstalledVoicePack> mine;
        std::vector<InstalledVoicePack> others;
        for (auto& p : installed_voice_packs(voices_folder)) {
            (upper(p.info.name) == wanted ? mine : others).push_back(std::move(p));
        }
        if (mine.empty()) {
            r.reason = std::string(voice_pack_reason::not_installed);
            return r;
        }
        // To the trash where there is one, else deleted; true when it is gone.
        const auto take_away = [&](const fs::path& folder) {
            bool trashed = false;
            try {
                trashed = trash ? trash(folder) : move_to_trash(folder);
            } catch (...) {
                trashed = false;
            }
            std::error_code ec;
            if (trashed && !fs::exists(folder, ec)) {
                r.trashed.push_back(folder);
                r.removed.push_back(folder);
                return true;
            }
            // Moved aside first, whole or not at all (a file in use: Windows
            // refuses), so no half pack is left listed; then deleted.
            fs::path old = folder;
            old += ".old";
            remove_quietly(old);
            fs::rename(folder, old, ec);
            if (ec) {
                return false;
            }
            remove_quietly(old);
            r.removed.push_back(folder);
            return true;
        };
        for (const auto& p : mine) {
            if (!take_away(p.folder)) {
                r.reason = std::string(voice_pack_reason::cant_remove);
                r.detail = upper(p.folder.filename().string());
                return r;
            }
        }
        // Its data folders, unless another installed pack carries the same.
        std::vector<std::string> data;
        for (const auto& p : mine) {
            for (const PackData& d : p.info.data) {
                if (std::find(data.begin(), data.end(), d.folder) == data.end()) {
                    data.push_back(d.folder);
                }
            }
        }
        std::vector<fs::path> going;
        for (const auto& folder : data) {
            const bool shared = std::any_of(others.begin(), others.end(), [&folder](const InstalledVoicePack& p) {
                return std::any_of(p.info.data.begin(), p.info.data.end(),
                                   [&folder](const PackData& d) { return d.folder == folder; });
            });
            const fs::path path = voices_folder / folder;
            std::error_code ec;
            if (shared) {
                r.kept.push_back(path);
            } else if (fs::exists(path, ec)) {
                going.push_back(path);
            }
        }
        if (!going.empty()) {
            if (data_use.let_go) {
                data_use.let_go();
            }
            for (const auto& path : going) {
                if (!take_away(path)) {
                    r.left.push_back(path);
                }
            }
            if (data_use.take_again) {
                try {
                    data_use.take_again();
                } catch (...) {
                }
            }
        }
        r.ok = true;
        return r;
    } catch (...) {
        r.ok = false;
        r.reason = std::string(voice_pack_reason::cant_remove);
        return r;
    }
}

} // namespace pun::platform
