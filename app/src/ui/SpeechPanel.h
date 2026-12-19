// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A SPEECH sound's words in SHAPE (issue #353, ADR 0374), over the waves.
// The plain part is pun/ui/speech_panel.hpp.
//
// - SyllablesView: the syllables as boxes, the sounding ones filled.
// - PickListView: a searched, paged list over the SOUND block. VOICE's has
//   GET VOICES... in its header (issue #394: SpeechEditor::on_get_voices).
// - SpeechPanel: one sound's TEXT, VOICE, LANGUAGE, UNDO, syllables and line.
// - SpeechEditor: SHAPE's two panels and their list; it publishes the edits.
//
// For a clip's own TEXT (issue #354): TextField and SyllablesView take no
// more than their text and their SpeechAudio; SpeechEditor::tick shows how
// they are fed.

#include "Controls.h"
#include "TextField.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/speech_panel.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pun::app {

class SyllablesView final : public juce::Component {
public:
    SyllablesView();
    // `old`: the speech is still the text's before the last edit (dim).
    // `sounding`: in order; the page follows the last of them.
    // `language`: the speech's, for the boxes' letters.
    void show(std::shared_ptr<const engine::SpeechAudio> speech, std::vector<std::size_t> sounding, bool old,
              std::string_view language = {});
    [[nodiscard]] const std::vector<juce::String>& texts() const noexcept { return texts_; }
    [[nodiscard]] const ui::SyllableRow& row() const noexcept { return row_; }
    [[nodiscard]] const std::vector<std::size_t>& sounding() const noexcept { return sounding_; }
    [[nodiscard]] std::size_t count() const noexcept { return texts_.size(); }

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void arrange();
    std::shared_ptr<const engine::SpeechAudio> speech_;
    std::vector<juce::String> texts_;
    std::vector<int> widths_;
    std::vector<std::uint32_t> words_;
    std::vector<std::size_t> sounding_;
    std::size_t show_ = 0;
    bool old_ = false;
    ui::SyllableRow row_;
};

class PickListView final : public juce::Component {
public:
    PickListView();
    std::function<void(const std::string& id)> on_pick;
    std::function<void()> on_close; // CLOSE, or Enter / Esc in the search
    std::function<void()> on_extra; // issue #394: the key left of the page keys (GET VOICES...)

    // `empty`: what it says without any item. `extra`: a key's text left of
    // the page keys (empty: none).
    void open(const juce::String& title, std::vector<ui::PickItem> items, const std::string& chosen,
              const juce::String& empty, const juce::String& extra = {});
    void close();
    [[nodiscard]] const ui::PickList& list() const noexcept { return list_; }
    [[nodiscard]] TextField& search() noexcept { return search_; }
    [[nodiscard]] TapButton& cell(std::size_t i) { return *cells_[i]; }
    [[nodiscard]] TapButton& close_button() noexcept { return close_; }
    [[nodiscard]] TapButton& extra_button() noexcept { return extra_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override {} // not the waves under it
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
    void refresh();
    juce::String title_;
    juce::String empty_;
    ui::PickList list_;
    ui::PickListLayout layout_;
    TextField search_;
    TapButton up_{"<"};
    TapButton down_{">"};
    TapButton close_{"CLOSE"};
    TapButton extra_{""};
    std::vector<std::unique_ptr<TapButton>> cells_;
};

// Issue #421 (ADR 0434): one held note's pitch from the sound's settings,
// under the syllables (ui::PitchLine).
class PitchLineView final : public juce::Component {
public:
    PitchLineView();
    void show(const ui::PitchLine& line);
    [[nodiscard]] const ui::PitchLine& line() const noexcept { return line_; }
    void paint(juce::Graphics& g) override;

private:
    ui::PitchLine line_;
};

class SpeechPanel final : public juce::Component {
public:
    SpeechPanel();

    struct View {
        juce::String name; // "A", "B"; empty for a sound alone
        juce::String voice;
        juce::String language;
        bool undo = false;
        ui::SpeechLine line;
        ui::PitchLine pitch; // issue #421
    };
    void show(const View& view, double now_ms);
    void set_learn(ui::LearnSession* learn, const engine::Mapping* mapping);
    // Issue #444 (ADR 0466): VOICE, LANGUAGE and UNDO children of `host`
    // (SpeechEditor, in SOURCE's cells), the TEXT field the panel's width.
    void set_keys_host(juce::Component* host);
    [[nodiscard]] bool keys_outside() const noexcept { return keys_host_ != nullptr; }

    [[nodiscard]] TextField& text() noexcept { return text_; }
    [[nodiscard]] TapButton& voice() noexcept { return voice_; }
    [[nodiscard]] TapButton& language() noexcept { return language_; }
    [[nodiscard]] TapButton& undo() noexcept { return undo_; }
    [[nodiscard]] SyllablesView& syllables() noexcept { return syllables_; }
    [[nodiscard]] PitchLineView& pitch_line() noexcept { return pitch_; }
    [[nodiscard]] const View& view() const noexcept { return view_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    View view_;
    ui::SpeechPanelLayout layout_;
    TextField text_;
    TapButton voice_{""};
    TapButton language_{""};
    TapButton undo_{"UNDO"};
    SyllablesView syllables_;
    PitchLineView pitch_;
    void place_pitch_line();
    juce::Component* keys_host_ = nullptr;
    int busy_step_ = 0;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    bool learning_ = false;
    juce::String learn_key_;
};

// Over the whole of SHAPE; only its panels and its list take the mouse.
class SpeechEditor final : public juce::Component {
public:
    explicit SpeechEditor(ui::ViewModel& model);
    ~SpeechEditor() override;

    // The frame has the keyboard again (the instrument keys).
    std::function<void()> return_focus;
    // Issue #394 (ADR 0416): GET VOICES... in VOICE's list (unset: not shown).
    std::function<void()> on_get_voices;

    // What can be said here and the renderer (the frame's; both outlive this).
    void set_speech(const ui::SpeechWork* work, std::vector<ui::PickItem> voices, std::vector<ui::PickItem> languages);
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping) noexcept { mapping_ = mapping; }

    // The sounds' places (empty: that one isn't SPEECH). Issue #444 (ADR
    // 0466): the edited sound's VOICE, LANGUAGE and UNDO in SOURCE's cells
    // (their label lines included; empty: not shown).
    struct Keys {
        ui::Rect voice;
        ui::Rect language;
        ui::Rect undo;
        engine::SoundSlot slot = engine::SoundSlot::a;
    };
    void place(const std::array<ui::Rect, 2>& areas, const Keys& keys);
    void place(const std::array<ui::Rect, 2>& areas) { place(areas, Keys{}); }
    // Once per frame, after SHAPE has published its own edits. `busy`: it is
    // dragging one; nothing is published meanwhile.
    void tick(const engine::SamplerZone& zone, bool has_zone, std::size_t track,
              const std::array<std::vector<ui::Playhead>, 2>& heads, bool busy, double now_ms);
    void set_opened(); // another set: what was typed and the sounds before

    // `zone` with SPEECH in `slot`, the sound there kept for UNDO.
    [[nodiscard]] engine::SamplerZone choose(const engine::SamplerZone& zone, std::size_t track, engine::SoundSlot slot);
    // The cursor in the sound's TEXT once its panel shows (a tap chose it).
    void type_next(engine::SoundSlot slot) noexcept { type_next_ = slot; }
    void languages_when_ready() noexcept { list_next_ = Picking::language; } // debug: A's list
    void voices_when_ready() noexcept { list_next_ = Picking::voice; }       // debug: A's VOICE list (issue #431)
    void next_voice(engine::SoundSlot slot);
    void toggle_languages(engine::SoundSlot slot);
    void undo(engine::SoundSlot slot);
    // Issue #436: the sound went (REMOVE B): nothing to UNDO back to.
    void forget_before(std::size_t track, engine::SoundSlot slot) noexcept { before_.drop(track, slot); }

    [[nodiscard]] SpeechPanel& panel(engine::SoundSlot slot) noexcept { return panels_[slot == engine::SoundSlot::b ? 1 : 0]; }
    [[nodiscard]] PickListView& list() noexcept { return list_; }
    [[nodiscard]] const ui::SoundsBefore& before() const noexcept { return before_; }

    void resized() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;

private:
    void show_keys();
    Keys keys_;
    juce::String keys_learn_;
    enum class Picking { none, voice, language };
    void open_list(Picking what, engine::SoundSlot slot);
    void close_list();
    void set_voice(engine::SoundSlot slot, const std::string& id);
    void typed(std::size_t i);
    void publish_text();
    void give_focus_back();

    ui::ViewModel& model_;
    const ui::SpeechWork* work_ = nullptr;
    std::vector<ui::PickItem> voices_;
    std::vector<ui::PickItem> languages_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;

    std::array<SpeechPanel, 2> panels_;
    PickListView list_;
    Picking picking_ = Picking::none;
    engine::SoundSlot picking_for_ = engine::SoundSlot::a;

    std::size_t track_ = ~std::size_t{0};
    engine::SamplerZone zone_;
    ui::SoundsBefore before_;
    struct Typed {
        std::size_t track = 0;
        engine::SoundSlot slot = engine::SoundSlot::a;
        std::string text;
    };
    ui::Pause<Typed> typed_{ui::text_pause_ms};
    std::array<std::shared_ptr<const engine::SpeechAudio>, 2> shown_{}; // last, while its text is made again
    std::optional<engine::SoundSlot> type_next_;
    Picking list_next_ = Picking::none; // debug: the list a demo opens once A's panel shows
};

} // namespace pun::app
