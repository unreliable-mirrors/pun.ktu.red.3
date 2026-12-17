// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// GET VOICES... (issue #394, ADR 0416): the VOICES packs on dl.ktu.red, over
// the SOUND block. Opened from SPEECH's VOICE list and from the SOUNDS
// picker's INSTRUMENTS tab (beside INSTALL PACK...), or a learned control
// (sound_sounds_get_voices).
//
// - Each open reads the index (platform::fetch_voice_index, from
//   --voices-index or https://dl.ktu.red/voices/index.json) and the voices
//   folder's packs, off the message thread: READING THE VOICES LIST... until
//   then; unreachable, one line says so (INSTALL PACK... still works).
// - The disclaimer at the top: SPEECH's line under a NEURAL voice.
// - A row per pack, STARTER first, then each language and its HIGH pack: the
//   name, its size, its voices and how many are NC / RES / ARR / ?; at its
//   right GET, UPDATE, or INSTALLED (dim). PAGE keys when they don't fit.
// - GET (or UPDATE) downloads on a thread of its own (platform::get_voice_pack:
//   to a .part in the voices folder, size and SHA-256 checked, installed,
//   deleted): the row's key shows the percentage, the line the bytes,
//   CANCEL stops it. One download at a time. It goes on with the panel
//   closed; its end is said in the message slot, and its voices are listed
//   at once (on_voices_installed, as INSTALL PACK... does).
// - Issue #426 (ADR 0451), #428 (ADR 0453): an installed pack's row has the
//   bin right of its key; tapped, cancel and confirm (4 s) with the line
//   "REMOVE VOICES ENGLISH: 34 VOICES, 2.2 GB?"; confirmed, its folder goes
//   to the system's trash (else deleted) on a thread of its own, with its
//   data folders no other
//   pack carries; "VOICES ENGLISH REMOVED", the VOICE list without its voices.
//
// No part takes keyboard focus: the instrument keys keep playing. The plain
// part is pun/ui/get_voices.hpp.

#include "Controls.h"

#include <pun/platform/voice_downloads.hpp>
#include <pun/platform/voice_pack.hpp>
#include <pun/ui/get_voices.hpp>
#include <pun/ui/speech_panel.hpp>
#include <pun/ui/top_bar.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

class GetVoicesPanel final : public juce::Component {
public:
    GetVoicesPanel();
    ~GetVoicesPanel() override; // a download running is cancelled and waited for

    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    // Opened or closed (the frame raises it).
    std::function<void(bool open)> on_open_changed;
    // Every SPEECH voice, listed again after an install (called on the
    // download's thread; unset: not listed), and the list, on the message thread.
    std::function<std::vector<ui::PickItem>()> list_voices;
    // Issue #396: around the install replacing its data folders (the speech
    // library lets go of the Japanese dictionary, and takes it again).
    platform::DataFolderUse data_folder_use;
    // Also after a removal (issue #426): the VOICE list without its voices.
    std::function<void(std::vector<ui::PickItem> voices)> on_voices_installed;
    // Issue #426: each folder a removal took away, on its thread (the speech
    // library lets go of a voice of it kept in memory; never the audio thread).
    std::function<void(const std::filesystem::path& folder)> release_voices;
    // Tests: reads the index and the packs from elsewhere (unset: the network or a file).
    platform::VoiceOpener opener;
    // Tests: where a removed pack goes (unset: the system's trash, else deleted).
    platform::MoveToTrash trash;

    void set_voices_folder(std::filesystem::path folder) { voices_folder_ = std::move(folder); }
    [[nodiscard]] const std::filesystem::path& voices_folder() const noexcept { return voices_folder_; }
    // An http(s) or file:// URL, or a path (--voices-index).
    void set_index(std::string where) { index_ = std::move(where); }
    [[nodiscard]] const std::string& index() const noexcept { return index_; }

    void open();
    void close();
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    // Once per frame, open or closed: the listing, the download's progress
    // and its end. `shown`: the SOUND block is on screen (else it closes).
    void tick(bool shown = true);

    [[nodiscard]] bool listing() const noexcept { return listing_.valid(); }
    void finish_listing(); // waits for the listing and takes it (tests)
    [[nodiscard]] bool offline() const noexcept { return offline_; }
    [[nodiscard]] const std::vector<platform::VoiceIndexPack>& packs() const noexcept { return packs_; }
    [[nodiscard]] const std::vector<ui::VoicePackRow>& rows() const noexcept { return rows_; }

    // GET / UPDATE on pack `index` (into packs()): false when another
    // download runs or there is no such pack.
    bool get(std::size_t index);
    void cancel();
    [[nodiscard]] bool downloading() const noexcept { return download_.valid(); }
    [[nodiscard]] std::optional<std::size_t> downloading_pack() const noexcept { return getting_; }
    void finish_download(); // waits for the download and takes it (tests)

    // Issue #426 (ADR 0451), the bin (issue #428, ADR 0453): REMOVE on pack
    // `index` (into packs()). ask_remove: the bin tapped, the line says what
    // goes ("REMOVE VOICES ENGLISH: 34 VOICES, 2.2 GB?"); true when the bin
    // may arm. remove: confirmed, removed on a thread of its own; true when
    // that started. Both false with the line saying why while a download or
    // another removal runs, or for a pack not installed. cancel_remove: the
    // bin cancelled or timed out, the question gone from the line.
    bool ask_remove(std::size_t index);
    bool remove(std::size_t index);
    void cancel_remove();
    [[nodiscard]] bool removing() const noexcept { return removal_.valid(); }
    [[nodiscard]] std::optional<std::size_t> removing_pack() const noexcept { return removing_; }
    [[nodiscard]] std::optional<std::size_t> asking_pack() const noexcept { return asking_; }
    void finish_removal(); // waits for the removal and takes it (tests)
    // The bin of row `i` of the shown page (nullptr: no such row, or the row
    // has none: not installed, or downloading, or being removed).
    [[nodiscard]] DeleteButton* remove_bin(std::size_t i) noexcept;

    void turn(int by);
    [[nodiscard]] std::size_t page() const noexcept { return page_; }
    [[nodiscard]] std::size_t pages() const noexcept;
    // The key at the right of row `i` of the shown page (nullptr: no such row).
    [[nodiscard]] TapButton* row_key(std::size_t i) noexcept;
    [[nodiscard]] juce::Rectangle<int> row_bounds(std::size_t i) const;
    [[nodiscard]] TapButton& cancel_button() noexcept { return cancel_; }
    [[nodiscard]] TapButton& close_button() noexcept { return close_; }
    [[nodiscard]] TapButton& up_button() noexcept { return up_; }
    [[nodiscard]] TapButton& down_button() noexcept { return down_; }
    [[nodiscard]] const juce::String& line() const noexcept { return line_; }
    [[nodiscard]] bool line_warns() const noexcept { return line_warn_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override {} // not what is under it

private:
    struct Listing {
        platform::VoiceIndexResult index;
        std::vector<platform::InstalledVoicePack> installed;
    };
    struct Progress {
        std::atomic<std::uint64_t> done{0};
        std::atomic<std::uint64_t> total{0};
        std::atomic<bool> installing{false};
        std::atomic<std::size_t> checked{0};
        std::atomic<std::size_t> voices{0};
        std::atomic<bool> cancel{false};
    };
    struct Outcome {
        platform::VoiceDownloadResult result;
        std::vector<platform::InstalledVoicePack> installed; // the folder listed again
        std::optional<std::vector<ui::PickItem>> voice_items;
    };
    struct Removal {
        platform::VoicePackRemoveResult result;
        std::vector<platform::InstalledVoicePack> installed; // the folder listed again
        std::optional<std::vector<ui::PickItem>> voice_items;
    };

    void start_listing();
    void take_listing();
    void take_download();
    void take_removal();
    void rebuild_rows(const std::vector<platform::InstalledVoicePack>& installed);
    void refresh();
    void set_line(const juce::String& text, bool warn);
    void say(const juce::String& text, bool warn);

    std::filesystem::path voices_folder_;
    std::string index_{platform::voices_index_url};
    bool open_ = false;

    std::future<Listing> listing_;
    bool offline_ = false;
    std::vector<platform::VoiceIndexPack> packs_;
    std::vector<ui::VoicePackRow> rows_;

    std::future<Outcome> download_;
    std::shared_ptr<Progress> progress_;
    std::optional<std::size_t> getting_; // the pack downloading (into packs_)
    std::string getting_name_;
    std::uint64_t shown_done_ = ~std::uint64_t{0};

    std::future<Removal> removal_;
    std::optional<std::size_t> removing_; // the pack being removed (into packs_)
    std::string removing_name_;
    std::optional<std::size_t> asking_; // the pack whose bin is armed (issue #428)

    ui::GetVoicesLayout layout_;
    std::size_t page_ = 0;
    juce::String line_;
    bool line_warn_ = false;

    TapButton cancel_{"CANCEL"};
    TapButton up_{"<"};
    TapButton down_{">"};
    TapButton close_{"CLOSE"};
    std::vector<std::unique_ptr<TapButton>> keys_;
    std::vector<std::unique_ptr<DeleteButton>> bins_; // REMOVE (issues #426, #428)
};

} // namespace pun::app
