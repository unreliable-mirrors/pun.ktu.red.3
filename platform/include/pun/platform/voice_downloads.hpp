// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// GET VOICES... (issue #394, ADR 0416): the VOICES packs on dl.ktu.red, listed
// from their index and downloaded by the app.
//
// The index, https://dl.ktu.red/voices/index.json:
//   { "format": 1,
//     "packs": [ { "id": "english", "name": "VOICES ENGLISH", "language": "ENGLISH",
//                  "quality": "medium", "version": "1.0.0", "size": 123456789,
//                  "sha256": "<64 hex digits>", "url": "https://dl.ktu.red/voices/...punk3pack",
//                  "voices": [ { "name": "LJSPEECH", "speakers": 1,
//                                "status": "FREE", "licence": "public-domain" }, ... ] }, ... ] }
// - A pack's "url" may be relative: to the index's own place (a staging copy,
//   a test's folder).
// - A pack entry without a name, a valid version, a size, a SHA-256 or a URL
//   is left out; a "format" above 1 is a newer app's (MADE BY A NEWER VERSION).
// - Listed in order: STARTER first, then each language (by name) with its
//   HIGH pack after it.
//
// A download goes to `<voices folder>/<id>.punk3pack.part`, its SHA-256 worked
// out as it arrives; then its size and hash are checked, it is installed with
// install_voice_pack (ADR 0413) and deleted, whatever came of it.
//
// Where the index and the packs are read from: an http(s) URL (JUCE's
// URL / WebInputStream: WinINet on Windows, NSURLSession on macOS, libcurl on
// Linux), a file:// URL or a file path. Tests pass their own opener.
//
// Any thread but the audio thread or the message thread (they block on the
// network); nothing throws out of these.

#include <pun/platform/pack_file.hpp>
#include <pun/platform/voice_pack.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace juce {
class InputStream;
}

namespace pun::platform {

inline constexpr std::string_view voices_index_url = "https://dl.ktu.red/voices/index.json";
inline constexpr int voices_index_format = 1;

namespace voice_download_reason {
// The index (or a pack) can't be opened: offline, the server down, no such file.
inline constexpr std::string_view unreachable = "CAN'T REACH THE VOICES";
// The index isn't the index: not JSON, no pack list.
inline constexpr std::string_view bad_index = "THE VOICES LIST IS DAMAGED";
// The bytes that came aren't the pack's: the size or the SHA-256 differ (the
// detail says which).
inline constexpr std::string_view damaged = "THE DOWNLOAD IS DAMAGED";
inline constexpr std::string_view cancelled = "CANCELLED";
} // namespace voice_download_reason

// SHA-256 (FIPS 180-4), fed in pieces.
class Sha256 {
public:
    Sha256() noexcept;
    void update(const void* data, std::size_t size) noexcept;
    // The digest as 64 lower-case hex digits; the object is spent after.
    [[nodiscard]] std::string hex();

private:
    void block(const std::uint8_t* p) noexcept;
    std::array<std::uint32_t, 8> h_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t used_ = 0;
    std::uint64_t length_ = 0;
};

struct VoiceIndexVoice {
    std::string name;
    int speakers = 1;
    std::string status;  // "FREE" ... (voice_licence_status_name); worked out from the licence when absent
    std::string licence; // "public-domain", "CC-BY-NC-SA-4.0"
    friend bool operator==(const VoiceIndexVoice&, const VoiceIndexVoice&) = default;
};

struct VoiceIndexPack {
    std::string id;       // "english-high"
    std::string name;     // "VOICES ENGLISH HIGH"
    std::string language; // "ENGLISH"; empty for STARTER
    std::string quality;  // "medium", "high"
    std::string version;  // "1.0.0"
    std::uint64_t size = 0;
    std::string sha256;   // lower case
    std::string url;      // resolved against the index's place
    std::vector<VoiceIndexVoice> voices;

    [[nodiscard]] bool starter() const;
    [[nodiscard]] bool high() const;
    // How many of its voices have this status.
    [[nodiscard]] std::size_t count(VoiceLicenceStatus status) const;
    friend bool operator==(const VoiceIndexPack&, const VoiceIndexPack&) = default;
};

struct VoiceIndexResult {
    std::vector<VoiceIndexPack> packs; // in the listing's order
    std::string reason;                // empty when read
    std::string detail;
    [[nodiscard]] bool ok() const noexcept { return reason.empty(); }
    explicit operator bool() const noexcept { return ok(); }
};

// The index's text; `base` is where it was read from (relative URLs are
// relative to it).
[[nodiscard]] VoiceIndexResult parse_voice_index(std::string_view json, std::string_view base = {});
// `url` from an index read at `base`: as it is when absolute (a scheme, or an
// absolute path), else beside `base`.
[[nodiscard]] std::string resolve_voice_url(std::string_view base, std::string_view url);

// Opens `where` (an http(s) or file:// URL, or a path) for reading; nullptr
// with `error` set when it can't. An http(s) answer other than 200 is an
// error ("HTTP 404").
using VoiceOpener = std::function<std::unique_ptr<juce::InputStream>(const std::string& where, std::string& error)>;
[[nodiscard]] std::unique_ptr<juce::InputStream> open_voice_source(const std::string& where, std::string& error);

// The index from `where` (the default opener when `open` is unset). Reasons:
// CAN'T REACH THE VOICES, THE VOICES LIST IS DAMAGED, MADE BY A NEWER VERSION.
[[nodiscard]] VoiceIndexResult fetch_voice_index(const std::string& where, const VoiceOpener& opener = {});

// What is installed of an index's pack: none, the same or a newer version
// (installed), an older one (update). By name, case ignored.
enum class VoicePackState : std::uint8_t { none, installed, update };
[[nodiscard]] VoicePackState voice_pack_state(const VoiceIndexPack& pack,
                                              const std::vector<InstalledVoicePack>& installed);

// The download's file: `<voices folder>/<id>.punk3pack.part` (the id as a
// folder name is made: lower case, other characters '-').
[[nodiscard]] std::filesystem::path voice_download_path(const std::filesystem::path& voices_folder,
                                                        const VoiceIndexPack& pack);

// Bytes arrived of the total; false cancels.
using DownloadProgress = std::function<bool(std::uint64_t done, std::uint64_t total)>;

struct VoiceDownloadResult {
    bool ok = false;
    bool cancelled = false;
    bool downloaded = false;  // the bytes came and checked; then the install's reason
    std::string reason;       // empty when installed
    std::string detail;
    std::optional<InstalledVoicePack> installed;

    explicit operator bool() const noexcept { return ok; }
};

// Downloads `pack` to its `.part` file (progress after each piece), checks
// its size and SHA-256, installs it into `voices_folder` (install_voice_pack,
// `install_progress` after each voice checked, `data_use` around replacing
// its data folders) and deletes the download.
// Cancelled, failed or installed, no `.part` is left.
VoiceDownloadResult get_voice_pack(const VoiceIndexPack& pack, const std::filesystem::path& voices_folder,
                                   const DownloadProgress& progress = {}, const PackProgress& install_progress = {},
                                   const VoiceOpener& opener = {}, const DataFolderUse& data_use = {});

} // namespace pun::platform
