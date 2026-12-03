// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The EXPORT panel (issue #160; ADR 0182, 0074): opened by EXPORT on the
// SONG CHAIN's line, upward, above the chain.
//
//   RANGE   SONG  FROM SEL  STEP  SCENE   - 8 BARS +   LENGTH 3:24 · 41 MB     CLOSE
//   FORMAT  WAV 16  WAV 24  WAV 32F  FLAC 16  FLAC 24   RATE  SET  44.1  48  96
//   TAIL    OFF  2 S  4 S  UNTIL SILENCE   STEMS  NORMALIZE           +----------+
//   FOLDER  C:\...\sets\exports                       CHANGE  CANCEL   |  RENDER  |
//                                                                      +----------+
//
// - The choices (ui::ExportChoices) are remembered in the app's settings
//   (export-settings.txt), written when one changes. The folder is the
//   set's `exports` folder; CHANGE picks another for the next export only.
// - RENDER captures the set (as a save does) and starts an ExportJob on its
//   worker. PREPARING n/N, then a percentage, fill the key; CANCEL stops it.
//   One export at a time: RENDER is greyed while one runs. Done: EXPORTED
//   <name> (m:ss) in the message slot with OPEN FOLDER; failed: a red
//   EXPORT FAILED: <reason>.
// - The panel keeps working while hidden (the job is polled by tick()).
// - MIDI learn (issue #160): RENDER is a learn target (chain_render); in
//   learn the panel's buttons stop acting.
//
// No part takes keyboard focus. The logic is in pun/ui/export_panel.hpp.

#include "Controls.h"
#include "ExportJob.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/document_copy.hpp>
#include <pun/ui/export_panel.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace pun::app {

// RENDER: a big framed key that its progress fills.
class ExportRenderKey final : public Control {
public:
    ExportRenderKey();
    // Repaints only on a change.
    void set_state(const juce::String& text, float fill, bool running);
    [[nodiscard]] const juce::String& text() const noexcept { return text_; }
    [[nodiscard]] float fill() const noexcept { return fill_; }
    [[nodiscard]] bool running() const noexcept { return running_; }
    void paint(juce::Graphics& g) override;

    std::function<void()> on_tap;

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    juce::String text_ = "RENDER";
    float fill_ = 0.0f;
    bool running_ = false;
};

class ExportPanel final : public juce::Component {
public:
    struct Hooks {
        // The set as a save captures it (SetSession::capture).
        std::function<engine::SetState()> capture;
        // The set's file (empty: untitled) and its name ("UNTITLED").
        std::function<std::filesystem::path()> set_path;
        std::function<std::string()> set_name;
        // The selected chain step (at 400), and the selected or playing scene.
        std::function<std::optional<std::size_t>()> selected_step;
        std::function<engine::SceneId()> scene;
        // How many tracks the TRACKS row has (the size estimate's stems).
        std::function<std::size_t()> track_count;
        std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
        // EXPORTED ... with OPEN FOLDER (which reveals `file`).
        std::function<void(const juce::String& text, const std::filesystem::path& file)> post_done;
        std::function<void()> on_close;
        // Tests: instead of the folder chooser (`done` gets the folder, or
        // an empty path when cancelled).
        std::function<void(const std::filesystem::path& initial, std::function<void(const std::filesystem::path&)> done)>
            choose_folder;
    };

    explicit ExportPanel(ui::ViewModel& model);
    ~ExportPanel() override;

    void set_hooks(Hooks hooks) { hooks_ = std::move(hooks); }
    // The settings file: read now (missing: the defaults), written when a
    // choice changes. Empty: in memory only.
    void set_settings_file(std::filesystem::path file);
    // Debug and tests (--export-folder): every export goes there instead of
    // the set's exports folder.
    void set_base_folder(std::filesystem::path folder) { base_folder_ = std::move(folder); }
    // MIDI learn: the bar's session and the mapping (not owned).
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping) noexcept { mapping_ = mapping; }

    // Once per frame, shown or not: polls the export, refreshes the panel.
    void tick(double now_ms);
    // RENDER (a tap, or a learned control): starts an export if none runs.
    // False when it could not start (the reason is posted).
    bool render();
    void cancel();
    // Another set was opened: the folder override and the scene's bars go.
    void set_opened();

    // From RENDER until its outcome is taken (the next tick after it ends).
    [[nodiscard]] bool running() const noexcept { return job_ != nullptr; }
    [[nodiscard]] ui::ExportRunProgress progress() const noexcept;
    [[nodiscard]] const ui::ExportChoices& choices() const noexcept { return choices_; }
    [[nodiscard]] const ui::ExportRangeOptions& options() const noexcept { return options_; }
    [[nodiscard]] const ui::ExportPanelLayout& panel_layout() const noexcept { return layout_; }
    [[nodiscard]] const juce::String& info_text() const noexcept { return info_; }
    [[nodiscard]] const juce::String& note_text() const noexcept { return note_; }
    [[nodiscard]] const juce::String& folder_text() const noexcept { return folder_text_; }
    [[nodiscard]] std::filesystem::path folder() const;
    [[nodiscard]] std::uint32_t scene_bars() const;
    [[nodiscard]] const ExportOutcome* last_outcome() const noexcept { return last_.get(); }

    // The buttons by name ("range0".."range3", "format0".., "rate0".., "tail0"..,
    // "stems", "normalize", "bars-", "bars+", "close", "change", "cancel").
    [[nodiscard]] TapButton* button(const std::string& name) noexcept;
    [[nodiscard]] ExportRenderKey& render_key() noexcept { return render_key_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    void tapped(const std::string& name);
    void refresh(bool force);
    void finish_job();
    void choices_changed();
    // `then_render`: RENDER asked for the folder first (Android, issue #274).
    void choose_folder(bool then_render = false);
    void message(const juce::String& text, ui::MessageKind kind);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] engine::SceneId scene() const;
    [[nodiscard]] std::optional<std::size_t> selected() const;

    ui::ViewModel& model_;
    Hooks hooks_;
    ui::ExportChoices choices_;
    ui::ExportRangeOptions options_;
    ui::ExportPanelLayout layout_;
    std::filesystem::path settings_file_;
    std::filesystem::path base_folder_;
    std::filesystem::path folder_override_; // CHANGE: the next export only
    // Issue #274 (Android): the picked folder each export is copied out to
    // (the files are written in the app's storage first), for this run.
    std::shared_ptr<platform::Document> out_folder_;
    juce::String out_name_;
    engine::SceneId bars_scene_ = engine::no_scene;
    std::uint32_t bars_override_ = 0; // 0: the scene's length
    std::vector<std::pair<std::string, std::unique_ptr<TapButton>>> buttons_;
    ExportRenderKey render_key_;
    std::unique_ptr<ExportJob> job_;
    std::unique_ptr<ExportOutcome> last_;
    std::unique_ptr<juce::FileChooser> chooser_;
    std::shared_ptr<ExportPanel*> self_; // the chooser's way back
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String info_, note_, folder_text_, bars_text_;
    juce::String key_; // what the panel was last refreshed for
    bool laid_learn_ = false;
};

} // namespace pun::app
