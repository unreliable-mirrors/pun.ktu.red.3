#pragma once

// The main window's content (ADR 0048, 0032; issue #76): the screen frame,
// drawn through a JUCE OpenGLContext. Every block is a placeholder with its
// name for now; the block issues fill them in.
//
// - Layout: ui::layout_frame (app/model), applied in resized().
// - Frame loop: a VBlankAttachment calls tick() at the display rate. tick()
//   updates the view model (draining the engine's events) and repaints
//   only the blocks whose text changed. With the GL context attached, a
//   repaint renders the dirty area into the context's cached frame buffer
//   on the GL thread, which then draws it to the screen.
// - Keys: F1-F4 the bottom-row switcher (tap latches, hold peeks), TAB the
//   INSTRUMENT / SCENES views. Everything else is left to the computer
//   keyboard source listening on the window (the instrument keys).
// - Diagnostics: measure_frames() times the frame loop; save_snapshot()
//   renders the frame to a PNG.

#include <pun/ui/frame_layout.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_opengl/juce_opengl.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

namespace pun::app {

// A named, empty block: a 1 px frame, its name and an optional live line.
class BlockPlaceholder final : public juce::Component {
public:
    BlockPlaceholder(juce::String name, juce::Colour colour, bool dim = false);

    void set_title(const juce::String& title);
    void set_detail(const juce::String& detail); // repaints only on a change
    void paint(juce::Graphics& g) override;

private:
    juce::String title_;
    juce::String detail_;
    juce::Colour colour_;
    bool dim_;
};

// The F1-F4 switcher's tiles: the shown tab filled, a peek dashed.
class SwitcherTiles final : public juce::Component {
public:
    struct Look {
        std::array<juce::String, ui::tab_count> names;
        ui::Tab shown = ui::Tab::context;
        ui::Tab latched = ui::Tab::context;
        bool peeking = false;
        bool folded = false;
        std::array<juce::Rectangle<int>, ui::tab_count> tiles; // in this component's coordinates
        bool operator==(const Look&) const = default;
    };
    void set(const Look& look); // repaints only on a change
    void paint(juce::Graphics& g) override;

private:
    Look look_;
};

class FrameComponent final : public juce::Component, private juce::OpenGLRenderer, private juce::Timer {
public:
    struct Options {
        ui::View view = ui::View::instrument;
        ui::BottomHeight bottom = ui::BottomHeight::normal;
        bool visuals = true;
        bool opengl = true;
    };

    FrameComponent(ui::ViewModel& model, Options options);
    ~FrameComponent() override;

    // Called once, the first time the frame paints (startup timings).
    std::function<void()> on_first_paint;
    // Called every frame after the view model's update (the app polls the
    // device adapter here).
    std::function<void(double now_ms)> on_tick;

    // Times the frame loop: `seconds` repainting only what changed, then
    // `seconds` repainting the whole frame every frame; `report` gets one
    // line per phase.
    void measure_frames(double seconds, std::function<void(const juce::String&)> report);

    // Renders the frame (software renderer) into a PNG.
    bool save_snapshot(const juce::File& file);

    [[nodiscard]] const ui::FrameLayout& frame_layout() const noexcept { return layout_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool is_key_down) override;

private:
    void tick();
    // While no vblank comes (minimised, display off), the timer ticks at
    // 10 Hz so the engine's queue keeps draining and the adapter is polled.
    void timerCallback() override;
    double last_tick_ms_ = 0.0;
    void apply_layout();
    void update_blocks(std::uint32_t dirty, double now_ms);
    void check_tab_release(double now_ms);
    [[nodiscard]] ui::Situation situation() const;

    // juce::OpenGLRenderer (GL thread): counts frames for measure_frames().
    void newOpenGLContextCreated() override;
    void renderOpenGL() override;
    void openGLContextClosing() override {}

    ui::ViewModel& model_;
    Options options_;
    ui::FrameLayout layout_;
    ui::Switcher switcher_;
    ui::Situation situation_;

    BlockPlaceholder top_bar_;
    BlockPlaceholder left_visuals_;
    BlockPlaceholder right_visuals_;
    BlockPlaceholder tracks_row_;
    BlockPlaceholder midi_fx_row_;
    BlockPlaceholder sound_;
    BlockPlaceholder stop_row_;
    BlockPlaceholder scene_grid_;
    BlockPlaceholder bottom_content_;
    SwitcherTiles switcher_tiles_;

    juce::OpenGLContext gl_;
    std::unique_ptr<juce::VBlankAttachment> vblank_;
    bool painted_ = false;

    // Frame timing (measure_frames). frames_ and gl_thread_ are written on
    // the GL thread.
    struct Measure;
    std::unique_ptr<Measure> measure_;
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<void*> gl_thread_{nullptr}; // a HANDLE to the GL thread
    std::atomic<std::uint64_t> paints_{0};
    std::atomic<double> paint_ms_total_{0.0};
    std::atomic<double> paint_ms_max_{0.0};
    double paint_start_ms_ = 0.0;
    bool force_full_repaint_ = false;
};

} // namespace pun::app
