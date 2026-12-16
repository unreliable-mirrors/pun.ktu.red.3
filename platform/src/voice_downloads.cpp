// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/voice_downloads.hpp>

#include "sound_zip.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr std::int64_t index_bytes_max = std::int64_t{8} << 20;
constexpr int connect_timeout_ms = 15000;
constexpr std::size_t piece_bytes = std::size_t{1} << 16;

std::string upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
    });
    return s;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    return s;
}

bool has_scheme(std::string_view s)
{
    const auto colon = s.find("://");
    if (colon == std::string_view::npos || colon == 0) {
        return false;
    }
    return std::all_of(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(colon), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '-' ||
               c == '.';
    });
}

bool starts_with_any_case(std::string_view s, std::string_view prefix)
{
    return s.size() >= prefix.size() && lower(std::string(s.substr(0, prefix.size()))) == prefix;
}

bool is_number(const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

std::string text_of(const juce::var& v) { return v.isString() ? v.toString().toStdString() : std::string(); }

std::optional<std::string> version_of(const juce::var& v)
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

bool is_sha256(const std::string& s)
{
    return s.size() == 64 &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// The listing's order: STARTER, then by language, a language's HIGH after it.
std::string language_key(const VoiceIndexPack& p)
{
    if (!p.language.empty()) {
        return upper(p.language);
    }
    std::string n = upper(p.name);
    if (n.ends_with(" HIGH")) {
        n.resize(n.size() - 5);
    }
    if (n.starts_with("VOICES ")) {
        n.erase(0, 7);
    }
    return n;
}

fs::path u8path(std::string_view s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string u8text(const fs::path& p)
{
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

void remove_quietly(const fs::path& path)
{
    std::error_code ec;
    fs::remove(path, ec);
}

constexpr std::array<std::uint32_t, 64> k_rounds{
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

constexpr std::uint32_t rotr(std::uint32_t x, int n) noexcept { return (x >> n) | (x << (32 - n)); }

} // namespace

// ---- SHA-256 -----------------------------------------------------------------------

Sha256::Sha256() noexcept
    : h_{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u}
{
}

void Sha256::block(const std::uint8_t* p) noexcept
{
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(p[4 * i]) << 24) | (static_cast<std::uint32_t>(p[4 * i + 1]) << 16) |
               (static_cast<std::uint32_t>(p[4 * i + 2]) << 8) | static_cast<std::uint32_t>(p[4 * i + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k_rounds[i] + w[i];
        const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h_[0] += a;
    h_[1] += b;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
    h_[5] += f;
    h_[6] += g;
    h_[7] += h;
}

void Sha256::update(const void* data, std::size_t size) noexcept
{
    const auto* p = static_cast<const std::uint8_t*>(data);
    length_ += static_cast<std::uint64_t>(size);
    while (size > 0) {
        if (used_ == 0 && size >= 64) {
            block(p);
            p += 64;
            size -= 64;
            continue;
        }
        const std::size_t n = std::min(size, buffer_.size() - used_);
        std::memcpy(buffer_.data() + used_, p, n);
        used_ += n;
        p += n;
        size -= n;
        if (used_ == buffer_.size()) {
            block(buffer_.data());
            used_ = 0;
        }
    }
}

std::string Sha256::hex()
{
    const std::uint64_t bits = length_ * 8u;
    const std::uint8_t one = 0x80;
    update(&one, 1);
    const std::uint8_t zero = 0;
    while (used_ != 56) {
        update(&zero, 1);
    }
    std::array<std::uint8_t, 8> len{};
    for (std::size_t i = 0; i < 8; ++i) {
        len[i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
    }
    update(len.data(), len.size());
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const std::uint32_t v : h_) {
        for (int s = 28; s >= 0; s -= 4) {
            out.push_back(digits[(v >> s) & 0xfu]);
        }
    }
    return out;
}

// ---- the index ---------------------------------------------------------------------

bool VoiceIndexPack::starter() const
{
    return lower(id) == "starter" || upper(name) == "VOICES STARTER";
}

bool VoiceIndexPack::high() const
{
    return lower(quality) == "high" || upper(name).ends_with(" HIGH");
}

std::size_t VoiceIndexPack::count(VoiceLicenceStatus status) const
{
    return static_cast<std::size_t>(std::count_if(voices.begin(), voices.end(), [status](const VoiceIndexVoice& v) {
        const auto s = voice_licence_status_from_name(v.status);
        return (s ? *s : voice_licence_status(v.licence)) == status;
    }));
}

std::string resolve_voice_url(std::string_view base, std::string_view url)
{
    if (url.empty() || has_scheme(url) || base.empty()) {
        return std::string(url);
    }
    if (u8path(url).is_absolute() || url.front() == '/' || url.front() == '\\') {
        return std::string(url);
    }
    if (has_scheme(base)) {
        const auto slash = base.rfind('/');
        const auto scheme_end = base.find("://") + 3;
        if (slash == std::string_view::npos || slash < scheme_end) {
            return std::string(base) + "/" + std::string(url);
        }
        return std::string(base.substr(0, slash + 1)) + std::string(url);
    }
    return u8text(u8path(base).parent_path() / u8path(url));
}

VoiceIndexResult parse_voice_index(std::string_view json, std::string_view base)
{
    VoiceIndexResult r;
    const auto fail = [&r](std::string_view reason, std::string detail = {}) {
        r.packs.clear();
        r.reason = std::string(reason);
        r.detail = std::move(detail);
        return r;
    };
    try {
        juce::var root;
        if (!detail::parse_json_text(json, root) || !root.isObject()) {
            return fail(voice_download_reason::bad_index, "NOT JSON");
        }
        if (!is_number(root["format"])) {
            return fail(voice_download_reason::bad_index, "NO FORMAT");
        }
        if (static_cast<double>(root["format"]) > voices_index_format) {
            return fail(pack_reason::newer_version);
        }
        const auto* list = root["packs"].getArray();
        if (list == nullptr) {
            return fail(voice_download_reason::bad_index, "NO PACKS");
        }
        for (const auto& item : *list) {
            if (!item.isObject()) {
                continue;
            }
            VoiceIndexPack p;
            p.id = text_of(item["id"]);
            p.name = text_of(item["name"]);
            p.language = text_of(item["language"]);
            p.quality = text_of(item["quality"]);
            const auto version = version_of(item["version"]);
            p.version = version.value_or(std::string());
            p.sha256 = lower(text_of(item["sha256"]));
            p.url = resolve_voice_url(base, text_of(item["url"]));
            const juce::var size = item["size"];
            const double bytes = is_number(size) ? static_cast<double>(size) : 0.0;
            if (p.name.empty() || !PackFile::valid_version(p.version) || !(bytes >= 1.0 && bytes < 1.0e15) ||
                !is_sha256(p.sha256) || p.url.empty()) {
                continue; // a broken entry: not offered
            }
            p.size = static_cast<std::uint64_t>(bytes);
            if (p.id.empty()) {
                p.id = lower(p.name);
            }
            if (const auto* voices = item["voices"].getArray()) {
                for (const auto& v : *voices) {
                    if (!v.isObject()) {
                        continue;
                    }
                    VoiceIndexVoice voice;
                    voice.name = text_of(v["name"]);
                    voice.speakers = is_number(v["speakers"]) ? std::max(1, static_cast<int>(v["speakers"])) : 1;
                    voice.status = upper(text_of(v["status"]));
                    voice.licence = text_of(v["licence"]);
                    p.voices.push_back(std::move(voice));
                }
            }
            r.packs.push_back(std::move(p));
        }
        std::stable_sort(r.packs.begin(), r.packs.end(), [](const VoiceIndexPack& a, const VoiceIndexPack& b) {
            if (a.starter() != b.starter()) {
                return a.starter();
            }
            const auto ka = language_key(a);
            const auto kb = language_key(b);
            if (ka != kb) {
                return ka < kb;
            }
            if (a.high() != b.high()) {
                return b.high();
            }
            return upper(a.name) < upper(b.name);
        });
    } catch (...) {
        return fail(voice_download_reason::bad_index);
    }
    return r;
}

// ---- reading -----------------------------------------------------------------------

std::unique_ptr<juce::InputStream> open_voice_source(const std::string& where, std::string& error)
{
    error.clear();
    try {
        if (starts_with_any_case(where, "http://") || starts_with_any_case(where, "https://")) {
            int status = 0;
            auto in = juce::URL(juce::String::fromUTF8(where.c_str())).createInputStream(
                juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                    .withConnectionTimeoutMs(connect_timeout_ms)
                    .withNumRedirectsToFollow(5)
                    .withStatusCode(&status));
            if (in == nullptr) {
                error = status != 0 ? "HTTP " + std::to_string(status) : "NO CONNECTION";
                return nullptr;
            }
            if (status != 0 && status != 200) {
                error = "HTTP " + std::to_string(status);
                return nullptr;
            }
            return in;
        }
        juce::File file;
        if (starts_with_any_case(where, "file://")) {
            file = juce::URL(juce::String::fromUTF8(where.c_str())).getLocalFile();
        } else {
            const fs::path path = u8path(where);
            file = juce::File(juce::String(path.wstring().c_str()));
        }
        if (!file.existsAsFile()) {
            error = "NOT FOUND";
            return nullptr;
        }
        auto in = std::make_unique<juce::FileInputStream>(file);
        if (!in->openedOk()) {
            error = "CAN'T READ IT";
            return nullptr;
        }
        return in;
    } catch (...) {
        error = "CAN'T READ IT";
        return nullptr;
    }
}

VoiceIndexResult fetch_voice_index(const std::string& where, const VoiceOpener& opener)
{
    VoiceIndexResult r;
    try {
        std::string error;
        auto in = opener ? opener(where, error) : open_voice_source(where, error);
        if (in == nullptr) {
            r.reason = std::string(voice_download_reason::unreachable);
            r.detail = error;
            return r;
        }
        juce::MemoryBlock bytes;
        const auto got = in->readIntoMemoryBlock(bytes, index_bytes_max + 1);
        if (got > index_bytes_max) {
            r.reason = std::string(voice_download_reason::bad_index);
            r.detail = "TOO BIG";
            return r;
        }
        if (got == 0) {
            r.reason = std::string(voice_download_reason::unreachable);
            r.detail = "NOTHING CAME";
            return r;
        }
        return parse_voice_index(std::string_view(static_cast<const char*>(bytes.getData()), bytes.getSize()), where);
    } catch (...) {
        r.reason = std::string(voice_download_reason::unreachable);
        return r;
    }
}

VoicePackState voice_pack_state(const VoiceIndexPack& pack, const std::vector<InstalledVoicePack>& installed)
{
    VoicePackState state = VoicePackState::none;
    for (const auto& p : installed) {
        if (upper(p.info.name) != upper(pack.name)) {
            continue;
        }
        if (PackFile::compare_versions(p.info.version, pack.version) >= 0) {
            return VoicePackState::installed;
        }
        state = VoicePackState::update;
    }
    return state;
}

fs::path voice_download_path(const fs::path& voices_folder, const VoiceIndexPack& pack)
{
    std::string stem = lower(pack.id.empty() ? pack.name : pack.id);
    for (char& c : stem) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            c = '-';
        }
    }
    while (!stem.empty() && stem.front() == '.') {
        stem.erase(0, 1);
    }
    if (stem.empty()) {
        stem = "voices";
    }
    return voices_folder / (stem + ".punk3pack.part");
}

// ---- downloading -------------------------------------------------------------------

VoiceDownloadResult get_voice_pack(const VoiceIndexPack& pack, const fs::path& voices_folder,
                                   const DownloadProgress& progress, const PackProgress& install_progress,
                                   const VoiceOpener& opener, const DataFolderUse& data_use)
{
    VoiceDownloadResult r;
    const fs::path part = voice_download_path(voices_folder, pack);
    const auto fail = [&r, &part](std::string_view reason, std::string detail = {}) {
        remove_quietly(part);
        r.reason = std::string(reason);
        r.detail = std::move(detail);
        return r;
    };
    try {
        std::error_code ec;
        fs::create_directories(voices_folder, ec);
        if (!fs::is_directory(voices_folder, ec)) {
            return fail(pack_reason::cant_make_folder);
        }
        std::string error;
        auto in = opener ? opener(pack.url, error) : open_voice_source(pack.url, error);
        if (in == nullptr) {
            return fail(voice_download_reason::unreachable, error);
        }
        Sha256 hash;
        std::uint64_t done = 0;
        {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            if (!out) {
                return fail(pack_reason::cant_write);
            }
            std::vector<char> piece(piece_bytes);
            if (progress && !progress(0, pack.size)) {
                out.close();
                r.cancelled = true;
                return fail(voice_download_reason::cancelled);
            }
            for (;;) {
                const int n = in->read(piece.data(), static_cast<int>(piece.size()));
                if (n <= 0) {
                    break;
                }
                const auto bytes = static_cast<std::size_t>(n);
                hash.update(piece.data(), bytes);
                done += static_cast<std::uint64_t>(bytes);
                if (done > pack.size) {
                    out.close();
                    return fail(voice_download_reason::damaged, "TOO BIG");
                }
                out.write(piece.data(), static_cast<std::streamsize>(bytes));
                if (!out) {
                    out.close();
                    return fail(pack_reason::cant_write);
                }
                if (progress && !progress(done, pack.size)) {
                    out.close();
                    r.cancelled = true;
                    return fail(voice_download_reason::cancelled);
                }
            }
            out.flush();
            if (!out) {
                out.close();
                return fail(pack_reason::cant_write);
            }
        }
        in.reset();
        if (done != pack.size) {
            return fail(voice_download_reason::damaged, done < pack.size ? "CUT SHORT" : "TOO BIG");
        }
        if (hash.hex() != pack.sha256) {
            return fail(voice_download_reason::damaged, "SHA-256");
        }
        r.downloaded = true;
        auto installed = install_voice_pack(part, voices_folder, install_progress, data_use);
        remove_quietly(part);
        r.ok = installed.ok;
        r.reason = std::move(installed.reason);
        r.detail = std::move(installed.detail);
        r.installed = std::move(installed.installed);
        return r;
    } catch (...) {
        return fail(pack_reason::cant_write);
    }
}

} // namespace pun::platform
