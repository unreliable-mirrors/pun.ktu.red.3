#pragma once

// SOUNDS... (issue #182, ADR 0208): the factory sounds picker. It covers the
// SOUND block (opaque) while open, so the TRACKS row, the MIDI FX row (GLIDE
// shows there) and the bottom row stay in view.
//
// - The five families as tabs, the shown family's sounds as big tiles (the
//   name, and what it is made of): a tap loads the sound at once, so you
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
// No part takes keyboard focus: the instrument keys keep playing while it
// is open. It acts on the press, as every control of the instrument. The
// logic is pun/ui/factory_sounds.hpp's (SoundPicker, plan_factory_sound,
// layout_sound_picker), unit tested.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <string>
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

    void set_library(const std::vector<ui::FactorySound>* library);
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
    // closes it (DONE).
    void tick(double now_ms, bool sound_block_shown);

    enum class Button { prev, next, undo, done, save };
    [[nodiscard]] const ui::SoundPicker& picker() const noexcept { return picker_; }
    [[nodiscard]] juce::Rectangle<int> tab_bounds(ui::SoundFamily family) const;
    [[nodiscard]] juce::Rectangle<int> tile_bounds(std::size_t place) const;
    [[nodiscard]] juce::Rectangle<int> button_bounds(Button b) const;
    [[nodiscard]] const juce::String& line() const noexcept { return line_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    void load(std::size_t index);
    void apply(const ui::FactorySound& sound);
    void relayout();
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
};

} // namespace pun::app
