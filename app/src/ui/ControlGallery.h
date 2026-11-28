// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The control gallery (issue #77): every primitive in every state, live,
// for checking the look and the gestures. Opened with --gallery, in its own
// window beside the frame; --gallery-snapshot=<png> renders it to a file.
// Its window has its own keyboard source, so the instrument keys play there
// too, whatever control was last clicked: no control takes focus.

#include "Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <vector>

namespace pun::app {

class ControlGallery final : public juce::Component {
public:
    ControlGallery();

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Renders the gallery into a PNG (software renderer).
    bool save_snapshot(const juce::File& file);
    // The mean time to paint the whole gallery once, over `runs` renders
    // into an image (software renderer), in ms.
    double measure_paint(int runs);
    // The same for one control alone (what a drag repaints).
    double measure_control_paint(int index, int runs);
    // How many primitives the gallery shows.
    [[nodiscard]] int control_count() const noexcept { return static_cast<int>(cells_.size()); }
    [[nodiscard]] juce::Component& control(int index) const { return *cells_[static_cast<std::size_t>(index)].control; }

    static constexpr int default_width = 1600;
    static constexpr int default_height = 1000;

private:
    struct Cell {
        juce::Component* control;
        juce::String caption; // the state, ALL CAPS
        int width;
        int height;
    };
    struct Section {
        juce::String title;
        std::vector<std::size_t> cells;
        int y = 0;
    };
    template <typename T, typename... Args>
    T& add(std::size_t section, const juce::String& caption, int width, int height, Args&&... args);
    void show(const juce::String& line);
    void select_target(std::size_t index);

    std::vector<std::unique_ptr<juce::Component>> owned_;
    std::vector<Cell> cells_;
    std::vector<Section> sections_;
    std::vector<TargetTile*> targets_;
    ui::EditStripState strip_state_;
    EditStrip strip_;
    juce::String last_;
};

} // namespace pun::app
