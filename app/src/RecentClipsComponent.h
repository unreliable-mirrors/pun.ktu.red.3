// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// KEEP and RECENT CLIPS (issue #38, ADR 0073) in the utility window. Not the
// product UI.
//
// KEEP writes the clip on screen (the selected track's current clip, else
// the test clip) to the clip library. RECENT CLIPS lists every kept clip,
// newest first: bars, note count, local time kept, name. A click loads the
// row on the library's thread; here it becomes a new clip (new id, fresh
// undo history) launched on the selected track at the launch quantize. A
// status line shows the last KEEP or load, an error in red.
// Message thread only. The list follows the library's revision() (an
// atomic), never the disk.

#include <pun/engine/engine.hpp>
#include <pun/platform/clip_library.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace pun::app {

class RecentClipsComponent final : public juce::Component, private juce::ListBoxModel {
public:
    // `library` may be null (then KEEP is off). `clip` gives the clip KEEP
    // keeps; `track` the track a picked clip launches on.
    RecentClipsComponent(engine::Engine& engine, platform::ClipLibrary* library,
                         std::function<engine::ClipId()> clip, std::function<std::size_t()> track);
    ~RecentClipsComponent() override;

    // From the window's timer: follows the library's revision.
    void update();

    void resized() override;

private:
    int getNumRows() override;
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override;
    void listBoxItemClicked(int row, const juce::MouseEvent&) override;

    void keep();
    void loaded(const platform::LoadedClip& loaded, const juce::String& name);
    void set_status(const juce::String& text, bool error);

    engine::Engine& engine_;
    platform::ClipLibrary* library_;
    std::function<engine::ClipId()> clip_;
    std::function<std::size_t()> track_;
    std::uint64_t revision_ = ~std::uint64_t{0};
    std::uint64_t load_serial_ = 0; // a newer pick makes older results stale
    std::vector<platform::RecentClip> rows_;

    juce::TextButton keep_{"KEEP"};
    juce::Label title_;
    juce::Label status_;
    juce::ListBox list_{"recent clips"};
};

} // namespace pun::app
