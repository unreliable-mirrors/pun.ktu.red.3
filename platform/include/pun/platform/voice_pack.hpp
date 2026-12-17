// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The VOICES pack (issue #349, ADR 0374, 0412, 0413): SPEECH's NEURAL voices
// in the instruments pack's container (ADR 0285, 0286). A `.punk3pack`, a zip
// holding
//   pack.json            { "format": 1, "app": "pun.ktu.red.3",
//                          "name": "VOICES", "version": "1.0.0",
//                          "credits": "..." (optional),
//                          "licensed_to": "..." (optional, as ADR 0297),
//                          "voices": [ { "name": "LJSPEECH" (optional),
//                                        "model": "en_US-ljspeech-medium.onnx",
//                                        "licence": "public-domain",
//                                        "source": "https://huggingface.co/...",
//                                        "language": "en" (optional: a piper-plus voice's,
//                                          the language this copy speaks; issue #398),
//                                        "licence_file": "en_US-ljspeech-medium.licence.txt"
//                                          (optional) }, ... ],
//                          "data": [ { "folder": "openjtalk-dic",
//                                      "licence": "BSD-3-Clause",
//                                      "source": "https://github.com/...",
//                                      "licence_file": "openjtalk-dic.licence.txt"
//                                        (optional) }, ... ] (optional) }
//   <model>              a Piper voice's model, stored (not deflated)
//   <model>.json         its config (Piper's own name: "<name>.onnx.json")
//   <licence_file>       the voice's licence and where it came from (text)
//   <folder>/<name>      a data folder's files (issue #395, ADR 0417)
//   README.txt etc.      other text, left alone
//
// A pack with "voices" (and no "sounds") is a VOICES pack; the instruments
// pack's reader refuses it (BROKEN PACK.JSON · NO SOUNDS), so the app asks
// is_voice_pack first. "licence" and "source" are required: a voice in a pack
// always says what it may be used under and where it came from. File names are
// plain names (no folders, no "..").
//
// Installing unpacks it: the voices folder (Documents/pun.ktu.red.3/voices,
// AppFolder::voices) gets a folder of the pack's own, named from the pack
// (`voices`, lower case; characters other than a-z, 0-9, '.', '_' and '-' as
// '-'), holding the models, their configs, the licence texts and pack.json,
// and beside each model its licence id (`<model>.licence`, ADR 0414).
// ONNX Runtime opens a model as a file, so it can't stay inside the zip (ADR
// 0412). The speech library finds the voices there (one folder level down).
// A newer version replaces the older; the same version installs again (a
// repair); an older one is refused. A data folder unpacks beside the pack's
// own (`voices/openjtalk-dic`), replacing the one there whenever its pack
// installs (newer, or a repair).
//
// Any thread but the audio thread. Nothing throws out of these: failures come
// back with a reason in capitals (pack_reason's, and the two below) and a
// detail naming what failed.

#include <pun/platform/pack_file.hpp>


#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::platform {

namespace voice_pack_reason {
// pack.json names a model (or its config, or a licence text) the zip doesn't hold.
inline constexpr std::string_view missing_voice = "A VOICE IS MISSING";
// A model isn't an ONNX model, or is cut short; or its config doesn't read as
// a Piper voice's (the detail says which and why).
inline constexpr std::string_view bad_voice = "A VOICE IS DAMAGED";
} // namespace voice_pack_reason

// A voice's licence status (issue #392, ADR 0414, 0415): what its licence
// lets a musician do, worked out from its own licence and its base voice's,
// whichever is more restrictive (the later here). Every Piper voice may go
// in a pack; SPEECH's VOICE list marks the last four.
enum class VoiceLicenceStatus : std::uint8_t {
    free,           // public domain, CC0, MIT, Apache, Unlicense
    credit,         // free with a credit: CC BY, CC BY-SA, GPL / AGPL, IIT Madras, custom licences
    non_commercial, // NC: songs made with it may not be sold
    research,       // research only (lessac and the voices trained from it)
    unknown,        // undocumented, or "see URL"
    reserved,       // all rights reserved
};

// "FREE", "CREDIT", "NC", "RESEARCH", "UNKNOWN", "RESERVED": pack.json's
// "status" and the first line of the file beside an installed model.
[[nodiscard]] std::string_view voice_licence_status_name(VoiceLicenceStatus status) noexcept;
[[nodiscard]] std::optional<VoiceLicenceStatus> voice_licence_status_from_name(std::string_view name) noexcept;
// A licence id's status (case ignored), from how it is spelled:
//   UNKNOWN   "", "unknown", "undocumented", "see-url", a URL;
//   RESEARCH  a part "research" ("blizzard-2013-research", "research-only");
//   RESERVED  "all-rights-reserved", a part "ARR";
//   NC        a part "NC" ("CC-BY-NC-SA-4.0");
//   FREE      "public-domain", "CC0-1.0", "MIT", "Apache-2.0", "Unlicense";
//   CREDIT    "CC-BY-...", "GPL-...", "AGPL-...", "LGPL-...", "IIT-Madras...",
//             "custom-...", "LicenseRef-...";
//   UNKNOWN   anything else.
// (Parts: separated by '-', ' ', '_' or '.'.)
[[nodiscard]] VoiceLicenceStatus voice_licence_status(std::string_view licence) noexcept;
// A voice's: its licence's, or its base voice's when that is more
// restrictive ("" base_licence: trained from scratch, no base).
[[nodiscard]] VoiceLicenceStatus voice_licence_status(std::string_view licence, std::string_view base_licence) noexcept;

// Beside each installed model, `<model>.licence`
// ("en_US-ljspeech-medium.onnx.licence"): two lines, the voice's status name
// and its licence id, from pack.json (issue #392). The speech library reads
// them into the voice's `licence_status` and `licence`; a voice copied in by
// hand has none.
inline constexpr std::string_view voice_licence_suffix = ".licence";

// The languages a piper-plus voice speaks in SPEECH (the speech library's
// plus::languages(): Japanese, English, Mandarin, Spanish, French,
// Portuguese; issue #398, ADR 0418), as its language_id_map names them, and
// the file beside an installed model saying which one it speaks
// (`<model>.language`, one line).
inline constexpr std::string_view voice_pack_languages[] = {"ja", "en", "zh", "es", "fr", "pt"};
inline constexpr std::string_view voice_language_suffix = ".language";

inline constexpr std::size_t voice_pack_voices_max = 64;
// A model is at most this big (Piper's are 20-120 MB).
inline constexpr std::uint64_t voice_model_bytes_max = std::uint64_t{1} << 30;

// A voice of a pack, as pack.json lists it.
struct PackVoice {
    std::string name;         // shown in the install note's count only; the app names a voice from its config
    std::string model;        // the zip entry: "en_US-ljspeech-medium.onnx"; its config is model + ".json"
    std::string licence;      // "public-domain", "CC-BY-4.0"
    std::string status;       // "FREE" ... (voice_licence_status_name); empty: worked out from `licence` at install
    std::string source;       // where it came from: a URL
    std::string licence_file; // the zip entry with the licence text; empty: none
    // A piper-plus voice's: the language this copy speaks ("en"; one of
    // voice_pack_languages), each language pack carrying its own copy (issue
    // #398, ADR 0418). Installed, `<model>.language` beside the model says
    // it, and the voice is listed in that language only. Empty: in each
    // language it speaks here.
    std::string language;
    // Its speaking pitch in Hz (issue #407, ADR 0433 decision 16): the median
    // F0 of a test text, measured by the builder (its default speaker for a
    // voice of several); the app shows HIGH, MID or LOW by it. 0: not
    // measured (an older pack; a whisper), and it shows none.
    double pitch = 0.0;

    [[nodiscard]] std::string config() const { return model + ".json"; }

    friend bool operator==(const PackVoice&, const PackVoice&) = default;
};

// A folder of data a pack unpacks beside its voices (issue #395, ADR 0417):
// the OpenJTalk dictionary, `openjtalk-dic`. Its files are the zip's entries
// `<folder>/<name>` (one level, plain names); installed, they are
// `<voices folder>/<folder>/<name>`, beside the pack's own folder, where the
// speech library looks for them.
struct PackData {
    std::string folder;       // "openjtalk-dic": lower case a-z, 0-9, '.', '_', '-'
    std::string licence;      // "BSD-3-Clause"
    std::string source;       // where it came from: a URL
    std::string licence_file; // the zip entry with its licence text (in the pack's own folder); empty: none

    friend bool operator==(const PackData&, const PackData&) = default;
};

inline constexpr std::size_t voice_pack_data_max = 8;

struct VoicePackInfo {
    std::string name;        // "VOICES"
    std::string version;     // "1.0.0"
    std::string credits;     // empty: none
    std::string licensed_to; // as PackInfo's (ADR 0297)
    std::vector<PackVoice> voices;
    std::vector<PackData> data; // optional (issue #395)

    friend bool operator==(const VoicePackInfo&, const VoicePackInfo&) = default;
};

struct VoicePackReadResult {
    std::optional<VoicePackInfo> pack; // set when read
    std::string reason;                // empty when read
    std::string detail;                // what failed: "EN_US-LJSPEECH-MEDIUM.ONNX: CUT SHORT"

    explicit operator bool() const noexcept { return pack.has_value(); }
};

class VoicePack {
public:
    // Whether `path` is a zip whose pack.json lists voices (cheap: pack.json
    // only). False for anything else, an instruments pack included.
    [[nodiscard]] static bool is_voice_pack(const std::filesystem::path& path);

    // pack.json, and that each model, config and licence text it lists is in
    // the zip, and each data folder has a file (nothing else read). Reasons:
    // PACK NOT FOUND, NOT A PACK, BROKEN PACK.JSON, MADE BY A NEWER VERSION, A
    // VOICE IS MISSING (also for a data folder or its licence text).
    [[nodiscard]] static VoicePackReadResult read(const std::filesystem::path& path);

    // read(), then each voice checked, one at a time: its config reads as a
    // Piper voice's (a sample rate, a phoneme id map with ^ _ $, eSpeak's
    // phonemes) and its model is an ONNX model whose top level reads to its
    // end, with a graph. A failure is the pack's: A VOICE IS DAMAGED, the
    // detail naming the file.
    [[nodiscard]] static VoicePackReadResult check(const std::filesystem::path& path,
                                                   const PackProgress& progress = {});

    // Writes a pack (the builder's, tests'): pack.json from `info`, then
    // `models[i]` (a .onnx on disk, its .onnx.json beside it) stored as
    // `info.voices[i].model`, its config deflated as `.config()`, and `extras`
    // (the licence texts, a README) deflated, then each file of
    // `data_folders[i]` (a folder on disk holding files only) deflated as
    // `info.data[i].folder`/<name>. Through `<path>.tmp` and a rename.
    // Reasons: CAN'T MAKE THE FOLDER, CAN'T WRITE THE FILE (also for a model,
    // config or data folder that can't be read, a data folder holding a
    // folder, or models or data folders not matching the voices or data one
    // to one).
    static SetWriteResult write(const std::filesystem::path& path, const VoicePackInfo& info,
                                const std::vector<std::filesystem::path>& models,
                                const std::vector<PackTextEntry>& extras = {},
                                const std::vector<std::filesystem::path>& data_folders = {});

    // pack.json's text, and a pack from it.
    [[nodiscard]] static std::string to_json(const VoicePackInfo& info);
    [[nodiscard]] static VoicePackReadResult from_json(std::string_view json);

    // The installed folder's name: "voices".
    [[nodiscard]] static std::string installed_folder_name(const VoicePackInfo& info);

    // Whether `bytes` read to their end as an ONNX model's top level (a
    // protobuf ModelProto: every field whole, a graph among them); empty when
    // they do, else what is wrong ("NOT AN ONNX MODEL", "CUT SHORT").
    [[nodiscard]] static std::string model_problem(std::string_view bytes);
    // Whether `json` reads as a Piper voice's config the speech library can
    // speak; empty when it does. Its phonemes: eSpeak NG's, upstream Piper's
    // Japanese ("japanese") or piper-plus's ("multilingual", one of
    // voice_pack_languages among its languages; issue #396, #398): else
    // PHONEMES OF ANOTHER KIND, NO LANGUAGE OF ITS HERE. `language` (a pack
    // voice's): a piper-plus voice must speak it (NO EN IN ITS LANGUAGES).
    [[nodiscard]] static std::string config_problem(std::string_view json, std::string_view language = {});
};

// A VOICES pack in the voices folder: a folder in it holding its pack.json.
struct InstalledVoicePack {
    std::filesystem::path folder;
    VoicePackInfo info;
};

// The VOICES packs installed in `voices_folder` (its folders with a pack.json
// that reads), by name. None for a folder that doesn't exist. Voices put there
// by hand (no pack.json) aren't packs and aren't listed here; the speech
// library finds them all the same.
[[nodiscard]] std::vector<InstalledVoicePack> installed_voice_packs(const std::filesystem::path& voices_folder);

struct VoicePackInstallResult {
    bool ok = false;
    std::string reason; // empty when installed
    std::string detail; // what failed; for A NEWER PACK IS INSTALLED, the installed version
    std::optional<InstalledVoicePack> installed; // when ok
    std::vector<std::filesystem::path> replaced; // older copies removed (folders)

    explicit operator bool() const noexcept { return ok; }
};

// Checks the pack (VoicePack::check), then unpacks it into
// `voices_folder`/installed_folder_name: into `<folder>.tmp` first (a model
// as `<model>.part` until whole), then the older folder moved away and the
// new one moved in. Each data folder the same way, beside it (into
// `<data folder>.tmp`, then moved in, the one there moved away), before the
// pack's own folder. The pack refused leaves the voices folder as it was. A
// newer version of the same name (case ignored) installed: A NEWER PACK IS
// INSTALLED. `progress(done, total)` after each voice checked. A data folder
// whose files are open can't be replaced (CAN'T WRITE THE FILE on Windows):
// `data_use.let_go` is called before the pack's data folders are moved
// (the speech library lets go of its dictionary,
// speech::set_japanese_dictionary("")), and `data_use.take_again` after,
// whatever came of it (issue #396); neither for a pack without data.
struct DataFolderUse {
    std::function<void()> let_go;
    std::function<void()> take_again;
};
VoicePackInstallResult install_voice_pack(const std::filesystem::path& pack,
                                          const std::filesystem::path& voices_folder,
                                          const PackProgress& progress = {}, const DataFolderUse& data_use = {});

// ---- removing a pack (issue #426, ADR 0451) ----------------------------------------

namespace voice_pack_reason {
// No installed pack of that name.
inline constexpr std::string_view not_installed = "NOT INSTALLED";
// Its folder is neither in the trash nor deleted (a file in use, no rights).
inline constexpr std::string_view cant_remove = "CAN'T REMOVE THE FOLDER";
} // namespace voice_pack_reason

// Moves a folder to the system's trash (recycle bin); true when it went
// there. False where there is none (then it is deleted instead).
using MoveToTrash = std::function<bool(const std::filesystem::path& folder)>;
// juce::File::moveToTrash: Windows' recycle bin, macOS' Trash, the
// freedesktop trash on Linux (false without one).
[[nodiscard]] bool move_to_trash(const std::filesystem::path& folder);

struct VoicePackRemoveResult {
    bool ok = false;
    std::string reason; // empty when removed
    std::string detail; // the folder that stayed
    std::vector<std::filesystem::path> removed; // the pack's folders, then its data folders gone
    std::vector<std::filesystem::path> trashed; // those of them in the trash (the rest deleted)
    std::vector<std::filesystem::path> kept;    // its data folders another installed pack carries
    std::vector<std::filesystem::path> left;    // its data folders that couldn't go (the pack itself did)

    explicit operator bool() const noexcept { return ok; }
};

// Removes the installed pack named `name` (case ignored, as
// installed_voice_packs reads them; a copy of an older version too): each of
// its folders to the trash (`trash`; unset: move_to_trash), else deleted.
// Then each data folder it brought, unless another installed pack lists the
// same folder: `data_use.let_go` before those go and `data_use.take_again`
// after (the speech library lets go of the Japanese dictionary), neither when
// none goes. A folder in the voices folder that isn't a pack is never
// touched. Reasons: NOT INSTALLED, CAN'T REMOVE THE FOLDER (detail: its name).
// Any thread but the audio thread; nothing throws out of it.
VoicePackRemoveResult remove_voice_pack(const std::filesystem::path& voices_folder, std::string_view name,
                                        const DataFolderUse& data_use = {}, const MoveToTrash& trash = {});

} // namespace pun::platform
