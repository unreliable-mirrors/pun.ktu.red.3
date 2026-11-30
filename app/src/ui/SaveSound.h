// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SAVE SOUND (issue #194, ADR 0223): the selected track's sound as a file of
// your own, `<sounds folder>\<category>\<name>.punk3sound`
// (Documents\pun.ktu.red.3\sounds by default; --sounds-folder=<dir>).
//
// - SaveSoundPanel: a stage-styled box over the SOUND block (as the SOUNDS...
//   picker), opened by SAVE SOUND in SHAPE or in the picker's header. NAME,
//   typed as a track's name is (Ctrl+R: upper case A-Z, 0-9, space, _ - . #,
//   at most 16), starts from the name the track shows. CATEGORY: a tile per
//   subfolder, + NEW to type one (the folder is made on the save; with no
//   folder yet, + NEW starts as MY SOUNDS). SAVE (Enter) and CANCEL (Esc).
//   It takes the keys while open (nothing plays while you type); Tab goes
//   between NAME and a new category.
// - A file that exists asks first (OVERWRITE / CANCEL, in the box).
// - The message slot says SAVED SOUND <name>, or a red NOT SAVED: <reason>
//   (the box stays open to try again).
// - Learnable: shape_save_sound (SHAPE SAVE SOUND). Pressed while the box
//   is open, it saves (as Enter).
//
// read_saved_sound() is the read path the MINE tab (#195) loads from
// (SoundPickerPanel::load_saved: a factory sound's apply, UNDO and DONE).
// Message thread only; the write is synchronous (one track's audio).

#include "SetSession.h"

#include <pun/platform/pack_file.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

// A saved sound read back as a sound to load (its name the file's, upper
// case). A file without a sound in it: EMPTY SOUND.
struct SavedSoundRead {
    std::optional<ui::FactorySound> sound;
    std::string reason; // empty when read

    explicit operator bool() const noexcept { return sound.has_value(); }
};
inline constexpr std::string_view empty_sound_reason = "EMPTY SOUND";
[[nodiscard]] SavedSoundRead read_saved_sound(const std::filesystem::path& path);

// Issue #244 (ADR 0285): a sound of an installed instruments pack
// (platform::installed_packs, PackInfo::sounds), decoded now, as a sound to
// load as read_saved_sound's: its name the pack's for it.
[[nodiscard]] SavedSoundRead read_pack_sound(const std::filesystem::path& pack, const platform::PackSound& sound);

// Writes engine track `track` as it is now (ui::sound_to_save) to `path`.
platform::SetWriteResult write_saved_sound(const ui::ViewModel& model, std::size_t track,
                                           const std::filesystem::path& path);

// The default sounds folder: Documents\pun.ktu.red.3\sounds.
[[nodiscard]] std::filesystem::path default_sounds_folder();

class SaveSoundPanel final : public juce::Component {
public:
    explicit SaveSoundPanel(ui::ViewModel& model);

    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    std::function<void()> on_close;     // saved or cancelled
    std::function<void()> return_focus; // the keys back to the instrument

    void set_folder(std::filesystem::path folder);
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return folder_; }

    // Opens on engine track `track`, NAME starting from `shown_name`.
    void open(std::size_t track, const std::string& shown_name);
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] std::size_t track() const noexcept { return track_; }
    void cancel();
    // SAVE: a file that exists asks first.
    void save();
    // Once per frame: another track selected, or the SOUND block gone, cancels.
    void tick(bool sound_block_shown);

    enum class Field { name, category };
    [[nodiscard]] Field field() const noexcept { return field_; }
    [[nodiscard]] const std::string& name_text() const noexcept { return name_.text(); }
    [[nodiscard]] const std::vector<std::string>& categories() const noexcept { return categories_; }
    // The category chosen (none: + NEW, typed).
    [[nodiscard]] std::optional<std::size_t> category() const noexcept { return category_; }
    [[nodiscard]] const std::string& new_category_text() const noexcept { return new_category_.text(); }
    void pick_category(std::size_t index);
    void pick_new_category();
    // The file SAVE writes (empty: no name or no category yet).
    [[nodiscard]] std::filesystem::path target() const;

    [[nodiscard]] juce::Rectangle<int> name_bounds() const;
    [[nodiscard]] juce::Rectangle<int> category_bounds(std::size_t index) const;
    [[nodiscard]] juce::Rectangle<int> new_category_bounds() const;
    [[nodiscard]] juce::Rectangle<int> save_bounds() const;
    [[nodiscard]] juce::Rectangle<int> cancel_bounds() const;
    [[nodiscard]] const juce::String& line() const noexcept { return line_; }
    [[nodiscard]] StagePrompt& prompt() noexcept { return prompt_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;

    static constexpr int pad = 8;
    static constexpr int gap = 8;
    static constexpr int header_h = 28;
    static constexpr int label_h = 20;
    static constexpr int name_h = 60;
    static constexpr int tile_w = 168;
    static constexpr int tile_h = 52;
    static constexpr int bar_h = 60;
    static constexpr int button_w = 132;

private:
    void relayout();
    void write(const std::filesystem::path& path, const std::string& name);
    void close();
    void set_line(const juce::String& text, bool warn);
    [[nodiscard]] std::string category_name() const;

    ui::ViewModel& model_;
    std::filesystem::path folder_;
    StagePrompt prompt_;
    bool open_ = false;
    std::size_t track_ = 0;
    ui::NameTyping name_;
    ui::NameTyping new_category_;
    std::vector<std::string> categories_;
    std::optional<std::size_t> category_;
    std::string last_category_; // the one saved into last: chosen at the next open
    Field field_ = Field::name;
    juce::String line_;
    bool line_warn_ = false;

    juce::Rectangle<int> name_r_;
    std::vector<juce::Rectangle<int>> category_r_;
    juce::Rectangle<int> new_r_;
    juce::Rectangle<int> line_r_;
    juce::Rectangle<int> save_r_;
    juce::Rectangle<int> cancel_r_;
};

} // namespace pun::app
