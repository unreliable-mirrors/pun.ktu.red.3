// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SOUNDS... (issue #182, ADR 0208): the factory sounds picker. It covers the
// SOUND block (opaque) while open, so the TRACKS row, the MIDI FX row (GLIDE
// shows there) and the bottom row stay in view.
//
// - The six families as tabs (issue #246: INSTRUMENTS the sixth), the shown
//   family's sounds as big tiles (the name, and what it is made of): a tap
//   loads the sound at once, so you
//   hear it as you browse; the loaded one is lit.
// - ◀ ▶ step through the family (round at the ends), learnable
//   (sound_sounds_prev / sound_sounds_next; closed, they open the picker).
// - UNDO puts the track back as it was when the picker opened (the sound,
//   the TRACK FX and MIDI FX chains, the modulator bank, the track's name)
//   and closes; DONE keeps the sound and closes.
// - A sound's modulators go into free slots; with none free it loads
//   without them and the message slot says so.
// - The track's name becomes the sound's (on_rename).
//
// Issue #195 (ADR 0223): the MINE tab after the families: your own sounds
// (<sounds folder>\<category>\<name>.punk3sound, SAVE SOUND's).
// - The categories as a second row (ALL first; MORE when they don't fit),
//   the sounds as tiles (name, category), a page at a time (PAGE).
// - A tap loads one (read_saved_sound, then load_saved: UNDO and DONE as for
//   a factory sound); ◀ ▶ step through the shown category.
// - RENAME (typed as SAVE SOUND's name: it takes the keys until Enter or
//   Esc) and DELETE (two-step: TAP AGAIN) act on the chosen tile.
// - The folder is listed off the message thread (names only) each time the
//   tab opens; a file is read when it is loaded. A broken one is never
//   loaded: its tile dims and a tap says why. An empty folder shows
//   "SAVE SOUND IN SHAPE TO ADD YOURS".
// - Learnable: MINE (sound_sounds_mine), ◀ ▶ as for the families.
//
// Issue #199 (ADR 0223): IMPORT... in the header (left of SAVE SOUND): the
// system chooser (async, *.sfz;*.dspreset; a stand-in for tests,
// choose_import), or a file dropped on a track (the frame opens the picker
// on it and calls import_file).
// - The file is parsed off the message thread (platform::import_sfz /
//   import_dspreset at the engine's rate): IMPORTING... in the message slot
//   and the line; another import waits for it (STILL IMPORTING).
// - Over 1 GB of audio, a box over the tiles asks first (OK / CANCEL).
// - Applied as the track's sound A KEYMAP (ui::plan_import: the zones, the
//   file's AMP envelope if it has one; B, the chains, the bank stay), the
//   track named after it; UNDO puts the track back as the picker opened,
//   DONE keeps it. The message slot says IMPORTED <NAME> · N ZONES, or a red
//   CAN'T IMPORT: <reason>.
// - The report (skipped opcodes and headers, missing samples, dropped
//   regions) in a box over the tiles, a page at a time (MORE), with OK;
//   none when the report is empty.
// - Closing the picker while it parses drops the import.
// - Learnable: IMPORT... (sound_sounds_import).
//
// Issue #245 (ADR 0285, 0288): the INSTRUMENTS tab (the sixth family's) in
// rows PIANO, ORGANS, STRINGS, CHOIR, PERCUSSION (pun/ui/instruments.hpp):
// the installed packs' sounds (platform::installed_packs, listed off the
// message thread each time the picker opens, and after an install),
// then the built-in ones. Without a pack, a wide tile says where to get it
// (a tap opens INSTALL PACK...), once ui::basic_pack_published (ADR 0357).
// - A pack sound is decoded off the message thread (read_pack_sound): its
//   tile lights at once, LOADING... in the line, and it loads when read (the
//   newest tap wins; closing the picker drops it). Then as a sound of your
//   own: UNDO and DONE, the track takes its name.
// - ◀ ▶ step through the tab in row order; PAGE (in the bar) when the rows
//   don't fit, following ◀ ▶.
// - INSTALL PACK... in the header: the system chooser (async, *.punk3pack; a
//   stand-in for tests, choose_pack), or a pack dropped on the app (the
//   frame calls install_pack). platform::install_pack runs off the message
//   thread, open or closed: its progress and its note ("INSTRUMENTS 1.0
//   INSTALLED · 18 SOUNDS", or PACK NOT INSTALLED: <reason>) in the message
//   slot and the line; the tab lists the packs again.
// - Learnable: INSTRUMENTS (sound_sounds_instruments), INSTALL PACK...
//   (sound_sounds_install_pack).
//
// Issue #253 (ADR 0297): every installed pack but BASIC INSTRUMENTS has a
// tab of its own after INSTRUMENTS, named after it, its rows by its groups
// (KEYS, DRUMS, BASS & GUITAR, TEXTURES, then others), under a header line
// (the pack, its version and count; a stamped pack's LICENSED TO <name> at
// its right). Loading, ◀ ▶, PAGE, UNDO and DONE as on INSTRUMENTS. The tab
// row shares its width evenly while each tab is at least tab_min_w wide;
// past that, the pack tabs that fit and MORE (the next ones). Learnable:
// sound_sounds_pack_<key>.
//
// Issue #349 (ADR 0413): a VOICES pack (platform::VoicePack, SPEECH's NEURAL
// voices) installs the same way, INSTALL PACK... or a drop: it unpacks into
// the voices folder (set_voices_folder), its progress counted in voices, its
// note "VOICES 1.0 INSTALLED · 2 VOICES". Then list_voices (on the install's
// worker) lists every voice again and on_voices_installed hands the list to
// the frame: the new voices are in VOICE at once, without a restart.
//
// Issue #394 (ADR 0416, 0419): GET VOICES... on the INSTRUMENTS tab, left of
// INSTALL PACK...: on_get_voices (the frame opens GetVoicesPanel, the VOICES
// packs to download). Learnable: sound_sounds_get_voices.
//
// No part takes keyboard focus (except RENAME while typing): the instrument
// keys keep playing while it is open. It acts on the press, as every control
// of the instrument. The logic is pun/ui/factory_sounds.hpp's (SoundPicker,
// plan_factory_sound, layout_sound_picker, layout_mine) and
// pun/ui/own_sounds.hpp's (OwnSounds), unit tested.

#include "SaveSound.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/pack_file.hpp>
#include <pun/platform/voice_pack.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/import_sound.hpp>
#include <pun/ui/instruments.hpp>
#include <pun/ui/own_sounds.hpp>
#include <pun/ui/speech_panel.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

class SoundPickerPanel final : public juce::Component {
public:
    explicit SoundPickerPanel(ui::ViewModel& model);

    // The track's name: the loaded sound's, or (UNDO) its own again ("" is
    // the default name).
    std::function<void(std::size_t track, const std::string& name)> on_rename;
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    // DONE or UNDO closed it.
    std::function<void()> on_close;
    // SAVE SOUND in the header (issue #194): the frame asks for a name.
    std::function<void()> on_save_sound;
    // RENAME's typing ended (issue #195): the keys back to the instrument.
    // Also after IMPORT...'s chooser (issue #199).
    std::function<void()> return_focus;
    // Issue #199: the rate an import's samples are converted to (the
    // engine's; unset: the files' own).
    std::function<double()> engine_rate;
    // Issue #199: IMPORT...'s chooser. Unset: the system's (async, filtered
    // to *.sfz;*.dspreset). Called with what to do with the file chosen (an
    // empty path: cancelled). Tests set a stand-in.
    std::function<void(std::function<void(std::filesystem::path)>)> choose_import;
    // Issue #245: INSTALL PACK...'s chooser, as choose_import (*.punk3pack).
    std::function<void(std::function<void(std::filesystem::path)>)> choose_pack;
    // Issue #349: every SPEECH voice, listed again after a VOICES pack is
    // installed (called on the install's worker thread; unset: not listed),
    // and the list, on the message thread.
    std::function<std::vector<ui::PickItem>()> list_voices;
    // Issue #396: around the install replacing its data folders (the speech
    // library lets go of the Japanese dictionary, and takes it again).
    platform::DataFolderUse data_folder_use;
    std::function<void(std::vector<ui::PickItem> voices)> on_voices_installed;
    // Issue #394 (ADR 0416): GET VOICES... on the INSTRUMENTS tab, beside INSTALL
    // PACK... (the frame opens the list; learnable as sound_sounds_get_voices).
    std::function<void()> on_get_voices;

    void set_library(const std::vector<ui::FactorySound>* library);
    // Issue #245: the packs folder (platform::default_packs_folder in the
    // app): listed off the message thread each time the picker opens (and
    // now, if open); packs install into it.
    void set_packs_folder(std::filesystem::path folder);
    [[nodiscard]] const std::filesystem::path& packs_folder() const noexcept { return packs_folder_; }
    // Issue #349: where a VOICES pack unpacks (AppFolder::voices in the app).
    void set_voices_folder(std::filesystem::path folder) { voices_folder_ = std::move(folder); }
    [[nodiscard]] const std::filesystem::path& voices_folder() const noexcept { return voices_folder_; }
    // Issue #195: the sounds folder MINE lists (SAVE SOUND's).
    void set_folder(std::filesystem::path folder);
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return folder_; }
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);

    // Opens on engine track `track`: `own_name` is the track's own name ("":
    // the default), `shown_name` the name it shows (a factory sound's name
    // picks its tab).
    void open(std::size_t track, std::string own_name, const std::string& shown_name);
    [[nodiscard]] bool is_open() const noexcept { return picker_.is_open(); }
    void done();
    void undo();
    void step(int direction);
    // A tile of the shown family (its place in it).
    void pick_shown(std::size_t place);
    void show_family(ui::SoundFamily family);
    // Issue #194: a sound of your own (read_saved_sound) loaded on the open
    // picker's track as a factory sound is: the instrument and both chains,
    // its modulators in free slots (the last sound's freed first), the
    // track's name; UNDO and DONE as for a factory sound. The channel and
    // the clips are untouched. False when the picker isn't open.
    bool load_saved(const ui::FactorySound& sound);
    // Once per frame: another track selected, or the SOUND block gone (SCENES),
    // closes it (DONE). MINE's listing arrives here; DELETE's arm runs out.
    void tick(double now_ms, bool sound_block_shown);

    // Issue #195: the MINE tab. Shown, it lists the folder again (off the
    // message thread; listing() until it is in).
    void show_mine();
    [[nodiscard]] bool listing() const noexcept { return listing_.valid(); }
    // Waits for the listing and takes it (tests; tick takes it when ready).
    void finish_listing();
    [[nodiscard]] const ui::OwnSounds& own() const noexcept { return own_; }
    // A category of the row (none: ALL); MORE; PAGE.
    void show_category(std::optional<std::size_t> category);
    void more_categories();
    void next_page();
    // A tile of the shown page (its place on it): chosen, and loaded unless broken.
    void pick_own(std::size_t place);
    // RENAME on the chosen sound: typing starts (it takes the keys); Enter
    // (or RENAME again) renames the file, Esc keeps it.
    void begin_rename();
    void commit_rename();
    void cancel_rename();
    [[nodiscard]] bool renaming() const noexcept { return rename_.active(); }
    [[nodiscard]] const std::string& rename_text() const noexcept { return rename_.text(); }
    // DELETE on the chosen sound: the first press arms it, the second deletes.
    void press_delete();
    [[nodiscard]] bool delete_armed() const noexcept { return delete_armed_; }

    // Issue #199: IMPORT... (the chooser), and an instrument file imported
    // onto the open picker's track (false: not open, or another import still
    // parsing or asking).
    void press_import();
    bool import_file(std::filesystem::path path);
    [[nodiscard]] bool importing() const noexcept { return parse_.valid(); }
    // Waits for the parse and takes it (tests; tick takes it when ready).
    void finish_import();
    [[nodiscard]] const ui::ImportFlow& import_flow() const noexcept { return import_; }
    // The box: the question's OK (true) / CANCEL; the report's OK and MORE.
    void answer_import(bool ok);
    void dismiss_report();
    void more_report();

    // Issue #245: the INSTRUMENTS tab.
    void show_instruments() { show_family(ui::SoundFamily::instruments); }
    [[nodiscard]] bool instruments_shown() const noexcept
    {
        return !picker_.mine() && picker_.pack().empty() && picker_.family() == ui::SoundFamily::instruments;
    }
    // Issue #253: the packs' own tabs, in the row's order (each an index
    // into packs()); one shown (by its place among them, or the pack's key:
    // false when no such pack is installed; closed or not yet listed, it is
    // shown when the listing comes); MORE.
    [[nodiscard]] const std::vector<std::size_t>& pack_tabs() const noexcept { return pack_tabs_; }
    void show_pack_tab(std::size_t tab);
    bool show_pack_key(std::string_view key);
    void more_pack_tabs();
    [[nodiscard]] bool pack_tab_shown() const noexcept { return !picker_.mine() && !picker_.pack().empty(); }
    // The pack whose tab is shown (an index into packs()).
    [[nodiscard]] std::optional<std::size_t> shown_pack() const;
    [[nodiscard]] juce::Rectangle<int> pack_tab_bounds(std::size_t tab) const;
    // The rows and the order of the tab shown in rows: INSTRUMENTS', or the
    // pack tab's.
    [[nodiscard]] const std::vector<ui::InstrumentRow>& tab_rows() const noexcept
    {
        return pack_tab_shown() ? pack_rows_ : rows_;
    }
    [[nodiscard]] const std::vector<ui::InstrumentItem>& tab_order() const noexcept
    {
        return pack_tab_shown() ? pack_order_ : order_;
    }
    // The pack tab's header line: its text and the licence line (empty: not stamped).
    [[nodiscard]] juce::String tab_line_text() const;
    [[nodiscard]] juce::String tab_licence_text() const;
    // Where the licence shows in the picker's header when the tab has no
    // room for its header line (empty: in the line, or not stamped).
    [[nodiscard]] juce::Rectangle<int> header_licence_bounds() const;
    [[nodiscard]] const std::vector<platform::InstalledPack>& packs() const noexcept { return packs_; }
    [[nodiscard]] const std::vector<ui::PackSoundEntry>& pack_sounds() const noexcept { return pack_sounds_; }
    [[nodiscard]] const std::vector<ui::InstrumentRow>& instrument_rows() const noexcept { return rows_; }
    [[nodiscard]] const std::vector<ui::InstrumentItem>& instrument_order() const noexcept { return order_; }
    // The item lit: the pack sound loading, else the one loaded from the tab.
    [[nodiscard]] std::optional<ui::InstrumentItem> instrument_current() const;
    // A tile of the tab (its place in the order): loaded (a pack's: read
    // off the message thread first).
    void pick_instrument(std::size_t place);
    [[nodiscard]] bool listing_packs() const noexcept { return pack_listing_.valid(); }
    void finish_pack_listing(); // waits for the listing and takes it (tests)
    [[nodiscard]] bool loading_pack_sound() const noexcept { return pack_load_.valid(); }
    void finish_pack_load(); // waits for the pack sound and loads it (tests)
    [[nodiscard]] std::size_t instruments_page() const noexcept { return instruments_page_; }
    // INSTALL PACK... (the chooser), and a pack installed (false: another
    // install still running). Neither needs the picker open.
    void press_install();
    bool install_pack(std::filesystem::path path);
    [[nodiscard]] bool installing() const noexcept { return install_.valid(); }
    void finish_install(); // waits for the install and takes it (tests)

    enum class Button { prev, next, undo, done, save, more, page, rename, del, import_file, box_ok, box_cancel, box_more,
                        install_pack, pack_tile, more_packs, tab_line, get_voices };
    [[nodiscard]] const ui::SoundPicker& picker() const noexcept { return picker_; }
    [[nodiscard]] juce::Rectangle<int> tab_bounds(ui::SoundFamily family) const;
    [[nodiscard]] juce::Rectangle<int> mine_bounds() const;
    // ALL (none) or a category's tab (empty: not on the row).
    [[nodiscard]] juce::Rectangle<int> category_bounds(std::optional<std::size_t> category) const;
    [[nodiscard]] juce::Rectangle<int> tile_bounds(std::size_t place) const;
    [[nodiscard]] juce::Rectangle<int> button_bounds(Button b) const;
    [[nodiscard]] const juce::String& line() const noexcept { return line_; }
    [[nodiscard]] bool line_warns() const noexcept { return line_warn_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;

    static constexpr double arm_ms = 3000.0; // DELETE's TAP AGAIN

private:
    void load(std::size_t index);
    void apply(const ui::FactorySound& sound);
    void load_own(std::size_t index);
    void refresh();
    void take_listing();
    void disarm() noexcept { delete_armed_ = false; }
    void set_line(const juce::String& text, bool warn);
    void relayout();
    void paint_mine(juce::Graphics& g);
    // Issue #199: the import.
    void take_import();
    void apply_import();
    void drop_import();
    void relayout_box();
    void paint_box(juce::Graphics& g);
    // Issue #245: the INSTRUMENTS tab.
    void rebuild_instruments();
    void take_pack_listing(std::vector<platform::InstalledPack> packs);
    void list_packs();
    void pick_item(ui::InstrumentItem item);
    void load_pack_sound(std::size_t entry);
    void take_pack_load();
    void drop_pack_load();
    void take_install();
    void follow_instrument();
    void paint_instruments(juce::Graphics& g);
    // Issue #253.
    [[nodiscard]] bool rows_tab_shown() const noexcept { return instruments_shown() || pack_tab_shown(); }
    [[nodiscard]] ui::PickerTabs picker_tabs() const noexcept { return {pack_tabs_.size(), first_pack_tab_}; }
    void rebuild_pack_tab();
    void follow_pack_tab();
    [[nodiscard]] bool box_shown() const noexcept
    {
        return import_.stage() == ui::ImportFlow::Stage::asking || import_.stage() == ui::ImportFlow::Stage::report;
    }
    [[nodiscard]] std::size_t per_page() const noexcept { return layout_.per_page; }
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    [[nodiscard]] static std::string action_of(Button b);

    ui::ViewModel& model_;
    ui::SoundPicker picker_;
    ui::SoundPickerLayout layout_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String line_; // what was loaded, or why its modulators were left out
    bool line_warn_ = false;
    std::string loaded_name_; // the last sound loaded (a factory or your own)

    // MINE (issue #195).
    std::filesystem::path folder_;
    ui::OwnSounds own_;
    std::future<ui::OwnSoundListing> listing_;
    std::optional<std::filesystem::path> loaded_own_; // the file of yours loaded last (the track is named after it)
    std::size_t first_category_ = 0;
    ui::NameTyping rename_;
    std::optional<std::size_t> rename_index_;
    bool delete_armed_ = false;
    double arm_until_ms_ = 0.0;
    double now_ms_ = 0.0;

    // IMPORT... (issue #199).
    ui::ImportFlow import_;
    std::future<ui::ImportedSound> parse_;
    std::vector<std::future<ui::ImportedSound>> dropped_; // parses of a closed picker, let run out
    ui::ImportBoxLayout box_;
    std::unique_ptr<juce::FileChooser> chooser_;

    // INSTRUMENTS (issue #245).
    struct InstallProgress {
        std::atomic<std::size_t> done{0};
        std::atomic<std::size_t> total{0};
        std::atomic<bool> voices{false}; // issue #349: a VOICES pack's (counted in voices)
    };
    struct InstallOutcome {
        platform::PackInstallResult result;
        std::vector<platform::InstalledPack> packs; // the folder listed again
        std::optional<platform::VoicePackInstallResult> voices; // issue #349: a VOICES pack's
        std::optional<std::vector<ui::PickItem>> voice_items;   // every voice, listed again
    };
    std::filesystem::path packs_folder_;
    std::filesystem::path voices_folder_;
    std::vector<platform::InstalledPack> packs_;
    std::vector<ui::PackSoundEntry> pack_sounds_;
    std::vector<ui::InstrumentRow> rows_;
    std::vector<ui::InstrumentItem> order_;
    std::future<std::vector<platform::InstalledPack>> pack_listing_;
    bool packs_listed_ = false; // the folder listed once (until then no wide tile)
    std::optional<std::size_t> chosen_pack_;  // the pack sound loaded last (an index into pack_sounds_)
    std::optional<std::size_t> pending_pack_; // the one being read
    std::future<SavedSoundRead> pack_load_;
    std::vector<std::future<SavedSoundRead>> dropped_loads_; // reads overtaken or of a closed picker, let run out
    std::size_t instruments_page_ = 0;
    std::future<InstallOutcome> install_;
    std::shared_ptr<InstallProgress> progress_;
    std::size_t progress_shown_ = 0; // the checked count said last
    std::unique_ptr<juce::FileChooser> pack_chooser_;

    // A tab per pack (issue #253).
    std::vector<std::size_t> pack_tabs_;          // the packs with a tab of their own (indices into packs_)
    std::vector<ui::InstrumentRow> pack_rows_;    // the shown pack tab's
    std::vector<ui::InstrumentItem> pack_order_;
    std::size_t first_pack_tab_ = 0;              // the row's first pack tab when they don't all fit
    std::string want_pack_;                       // a pack tab asked for (its key) before the listing came
};

} // namespace pun::app
