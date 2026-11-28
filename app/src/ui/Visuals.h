// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The VISUALS block (issue #89; ADR 0076, 0032): a monochrome GIF seen
// through a 1 px mask that the music lights, in the two side columns (left:
// what is played in; right: what comes out) and full-screen (VIS, F11).
//
// - GifLoader decodes a GIF (ui::gif, our own decoder: every frame) on its
//   own thread, never the audio, message or GL thread.
// - VisualsRenderer draws on the GL thread, before JUCE draws the components
//   over it: one luminance texture per GIF frame, uploaded once (a few
//   frames per display frame, the old GIF running meanwhile), and a
//   fragment shader that computes the mask, the look, the colour and the
//   brightness per pixel, as ui::visuals::render() does on the CPU. The
//   areas' components are transparent there, so the GL picture shows
//   through. GPU time is measured with timer queries (the 3 ms budget).
// - VisualsComponent is an area: transparent with OpenGL (only the track
//   words' patch is painted), or the CPU picture (snapshots, --no-opengl).
// - VisStripComponent is the VIS strip over the top bar (hold VIS or
//   Shift+F11), VisPickerComponent the GIF picker under it.
// - VisualsController ties them to the frame: the settings (saved to a file
//   per machine until sets exist), the feed, the safety caps, the words.
//
// The logic is in pun/ui/visuals.hpp and pun/ui/gif_decoder.hpp, unit
// tested.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/visuals.hpp>

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_opengl/juce_opengl.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pun::app {

// A decoded GIF, never changed once made: shared by the message thread (the
// CPU path) and the GL thread (the uploads).
using GifFrames = std::shared_ptr<const ui::gif::Frames>;

// The default GIFs compiled into the exe (assets/visuals/defaults/NN.gif).
namespace default_gifs {
[[nodiscard]] std::array<bool, ui::visuals::default_slots> available();
[[nodiscard]] std::span<const std::uint8_t> bytes(int slot); // empty when the slot has none
} // namespace default_gifs

// ---------------------------------------------------------------------------

class GifLoader final : private juce::Thread {
public:
    struct Done {
        std::uint64_t id = 0;
        int slot = 0;           // the default slot, or -1
        juce::String path;      // a file's
        GifFrames frames;       // null when refused
        ui::gif::Error error = ui::gif::Error::none;
        double ms = 0.0;        // decoding time
    };
    GifLoader();
    ~GifLoader() override;
    // A default slot (0-9), or a file (slot -1). The newest request wins.
    std::uint64_t load(int slot, const juce::File& file);
    std::optional<Done> poll();          // the message thread
    [[nodiscard]] bool busy() const noexcept { return busy_.load(); }
    // Blocks until the queue is empty (tests, snapshots).
    bool wait_idle(int timeout_ms);

private:
    void run() override;
    struct Request {
        std::uint64_t id = 0;
        int slot = 0;
        juce::File file;
    };
    std::mutex mutex_;
    std::optional<Request> request_;
    std::deque<Done> done_;
    std::uint64_t next_id_ = 1;
    std::atomic<bool> busy_{false};
    juce::WaitableEvent wake_;
};

// ---------------------------------------------------------------------------

class VisualsRenderer {
public:
    struct Scene {
        std::vector<ui::visuals::Area> areas; // in the frame's logical pixels
        GifFrames gif;
        std::size_t frame = 0;
        std::size_t prev = 0;
        friend bool operator==(const Scene&, const Scene&) = default;
    };
    ~VisualsRenderer();

    // The message thread: what to draw next.
    void set_scene(Scene scene);

    // The GL thread.
    void context_created(juce::OpenGLContext& context);
    void context_closing();
    // Clears to the background and draws the areas (the components follow).
    void render(juce::OpenGLContext& context, int frame_width, int frame_height);

    [[nodiscard]] bool ready() const noexcept { return ready_.load(); }
    [[nodiscard]] bool failed() const noexcept { return failed_.load(); }
    [[nodiscard]] juce::String info() const;                // GL version, texture format, errors
    // GPU time of the visuals' draw (timer queries; -1: not measured yet).
    [[nodiscard]] double gpu_ms() const noexcept { return gpu_ms_.load(); }
    [[nodiscard]] std::uint64_t gpu_samples() const noexcept { return gpu_samples_.load(); }
    // The frames of the GIF drawn now (uploads done).
    [[nodiscard]] std::size_t uploaded_frames() const noexcept { return uploaded_.load(); }
    // A read-back of the next render (the visuals alone, before the
    // components): --snapshot writes it next to the snapshot. With
    // min_serial, the next render of that scene or a later one
    // (--capture-frames, issue #205: not one that started before the scene
    // was set).
    void request_capture(std::uint64_t min_serial = 0);
    [[nodiscard]] std::optional<juce::Image> take_capture();
    // Counts the scenes set (issue #205).
    [[nodiscard]] std::uint64_t scene_serial();

private:
    void upload_some();
    void draw_area(const ui::visuals::Area& a, float scale, int frame_h_px, bool have_gif);

    std::mutex mutex_;
    Scene scene_;
    std::uint64_t scene_serial_ = 0; // under mutex_
    std::atomic<bool> ready_{false};
    std::atomic<bool> failed_{false};
    std::atomic<double> gpu_ms_{-1.0};
    std::atomic<std::uint64_t> gpu_samples_{0};
    std::atomic<std::size_t> uploaded_{0};
    std::atomic<bool> capture_wanted_{false};
    std::atomic<std::uint64_t> capture_min_serial_{0};
    std::optional<juce::Image> capture_;
    juce::String info_;

    // GL thread only.
    std::unique_ptr<juce::OpenGLShaderProgram> program_;
    unsigned int vbo_ = 0;
    unsigned int vao_ = 0;
    bool red_format_ = false;
    bool timer_queries_ = false;
    std::array<unsigned int, 4> queries_{};
    std::array<bool, 4> query_used_{};
    std::size_t query_next_ = 0;
    std::vector<unsigned int> textures_;   // the GIF drawn
    GifFrames textures_gif_;
    std::vector<unsigned int> uploading_;  // the next GIF's, as they go up
    GifFrames uploading_gif_;
};

// ---------------------------------------------------------------------------

class VisualsComponent final : public juce::Component {
public:
    explicit VisualsComponent(bool full);

    // With OpenGL drawing the picture this component is transparent but for
    // the words; without, it draws the CPU picture.
    void set_gpu(bool gpu);
    [[nodiscard]] bool gpu() const noexcept { return gpu_; }
    // The CPU path's picture: repaints when it changed (areas in the frame).
    void set_picture(const GifFrames& gif, std::size_t frame, std::size_t prev, std::vector<ui::visuals::Area> areas);
    // The track words (top left on a dark patch), and a dim note (NO GIF...).
    // `next`: a line soon pushed (the next bar), its image made ahead (issue #150).
    void set_words(const std::deque<std::string>& lines, bool show, const std::string& next = {});
    void set_note(const juce::String& note);
    // The patch's bounds in this component (the words fit in it).
    [[nodiscard]] juce::Rectangle<int> patch() const;

    void paint(juce::Graphics& g) override;

private:
    bool full_;
    bool gpu_ = false;
    GifFrames gif_;
    std::size_t frame_ = 0;
    std::size_t prev_ = 0;
    std::vector<ui::visuals::Area> areas_;
    juce::Image image_;
    bool image_dirty_ = true;
    std::vector<juce::String> words_;
    bool show_words_ = true;
    juce::String next_word_;
    juce::String note_;
};

// ---------------------------------------------------------------------------

class VisStripComponent final : public juce::Component {
public:
    struct Look {
        ui::visuals::Settings shown;
        juce::String gif_name;
        juce::String gif_detail;   // frames, DECODING, GIF SLOWED
        bool pending = false;      // a GIF or LOOK change waits for the bar
        bool picker_open = false;
        bool learn = false;
        std::string learn_target;
        std::array<juce::String, ui::visuals::vis_part_count> tags; // learned controls
        int right = 0;             // the strip's right end (PANIC's left)
        bool operator==(const Look&) const = default;
    };
    VisStripComponent();
    void set_look(const Look& look); // repaints on a change
    [[nodiscard]] const ui::visuals::VisStripLayout& layout() const noexcept { return layout_; }
    // A tap on a part (x in this component).
    std::function<void(ui::visuals::VisPart part, int x)> on_part;

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void resized() override;

private:
    void paint_part(juce::Graphics& g, ui::visuals::VisPart part) const;
    Look look_;
    ui::visuals::VisStripLayout layout_;
};

class VisPickerComponent final : public juce::Component {
public:
    struct Row {
        juce::String name;
        juce::String detail;
        bool available = true;
        bool current = false;
        bool load = false;  // LOAD GIF...
        bool operator==(const Row&) const = default;
    };
    VisPickerComponent();
    void set_rows(std::vector<Row> rows);
    [[nodiscard]] const std::vector<Row>& rows() const noexcept { return rows_; }
    std::function<void(std::size_t row)> on_pick;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    std::vector<Row> rows_;
};

// ---------------------------------------------------------------------------

class VisualsController {
public:
    // A lane: one per track in the TRACKS row's order.
    struct Lane {
        std::size_t engine = 0;
        std::uint8_t colour = 0;
        int number = 1;
        std::string name;
    };
    struct Options {
        bool opengl = true;
        std::optional<ui::visuals::Demo> demo;
        juce::File settings_file; // where the choice is kept (none: not kept)
    };

    VisualsController(ui::ViewModel& model, Options options);
    ~VisualsController();

    // The components, for the frame to add (it owns their places).
    [[nodiscard]] VisualsComponent& left() noexcept { return left_; }
    [[nodiscard]] VisualsComponent& right() noexcept { return right_; }
    [[nodiscard]] VisualsComponent& full() noexcept { return full_; }
    [[nodiscard]] VisStripComponent& strip() noexcept { return strip_; }
    [[nodiscard]] VisPickerComponent& picker() noexcept { return picker_; }
    [[nodiscard]] VisualsRenderer& renderer() noexcept { return renderer_; }
    [[nodiscard]] ui::visuals::Control& control() noexcept { return control_; }
    [[nodiscard]] const ui::visuals::GpuBudget& budget() const noexcept { return budget_; }
    [[nodiscard]] const GifFrames& gif() const noexcept { return gif_; }
    [[nodiscard]] GifLoader& loader() noexcept { return loader_; }

    // The frame: where the areas are (empty: off), full-screen or not, the
    // window, and the strip's right end.
    void set_layout(juce::Rectangle<int> left, juce::Rectangle<int> right, bool fullscreen,
                    juce::Rectangle<int> window, int strip_right);
    // Once per display frame, after the view model's update.
    void tick(double now_ms, const ui::KeysView& keys, std::span<const Lane> lanes);
    // The GL context: ready and drawing (the areas go transparent).
    void set_gl_ready(bool ready);

    // The strip and the picker.
    [[nodiscard]] bool strip_open() const noexcept { return strip_open_; }
    void open_strip(bool open);
    void open_picker(bool open);
    [[nodiscard]] bool picker_open() const noexcept { return picker_open_; }
    // Esc: closes the picker, then the strip. True when it did.
    bool escape();

    // A vis_* app action (a learned MIDI control, a mapping file, the strip).
    void perform(const ui::visuals::VisAction& action, bool pressed, float value, double now_ms);
    // A GIF file the user picked (LOAD GIF..., a drop).
    void load_file(const juce::File& file);

    // MIDI learn (the bar's session) and the mapping the tags come from.
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping) noexcept { mapping_ = mapping; }

    // The frame's hooks.
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    std::function<void()> on_layout_changed;   // ON / OFF or the strip changed what shows
    std::function<void()> on_open_file;        // LOAD GIF... (the frame opens the chooser)
    std::function<void(bool paused)> on_paused; // the GPU budget froze the visuals (VIS ||)
    std::function<void()> request_gl_repaint;  // the picture changed

    // Snapshots: the CPU picture in every area, then back.
    void begin_cpu_snapshot();
    void end_cpu_snapshot();
    // Statistics for --measure-frames.
    [[nodiscard]] juce::String stats() const;
    [[nodiscard]] bool on() const noexcept { return control_.settings().on; }

private:
    void poll_loader();
    void save_settings();
    void load_settings();
    void update_strip(double now_ms);
    void update_picker();
    void strip_part(ui::visuals::VisPart part, int x);
    void push_words(double now_ms, const ui::KeysView& keys, std::span<const Lane> lanes);
    [[nodiscard]] juce::String gif_name(const ui::visuals::Settings& s) const;

    ui::ViewModel& model_;
    Options options_;
    ui::visuals::Control control_;
    ui::visuals::Feed feed_;
    ui::visuals::StrobeGuard strobe_in_;
    ui::visuals::StrobeGuard strobe_out_;
    ui::visuals::GpuBudget budget_;
    ui::visuals::FrameClock clock_;
    ui::visuals::NoteLines words_in_;
    ui::visuals::NoteLines words_out_;
    GifLoader loader_;
    std::uint64_t load_id_ = 0;
    // A GIF's identity: a default slot, or a file (slot -1).
    struct GifKey {
        int slot = -2;
        std::string path;
        bool operator==(const GifKey&) const = default;
    };
    static GifKey key_of(const ui::visuals::Settings& s) { return {s.slot, s.slot < 0 ? s.path : std::string()}; }
    void start_load(const GifKey& key);
    GifKey gif_key_;               // what gif_ is
    GifFrames next_gif_;           // decoded ahead: a change waiting for the bar
    GifKey next_key_;
    GifKey loading_key_;
    bool loading_ = false;
    std::uint64_t gpu_seen_ = 0;
    double demo_t0_ = 0.0;
    GifFrames gif_;
    int divisor_ = 1;
    double divisor_bpm_ = 0.0;
    VisualsRenderer renderer_;
    VisualsComponent left_;
    VisualsComponent right_;
    VisualsComponent full_;
    VisStripComponent strip_;
    VisPickerComponent picker_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;

    juce::Rectangle<int> left_area_;
    juce::Rectangle<int> right_area_;
    juce::Rectangle<int> window_;
    bool fullscreen_ = false;
    int strip_right_ = 0;
    bool strip_open_ = false;
    bool picker_open_ = false;
    bool gl_ready_ = false;
    bool snapshot_ = false;
    bool paused_ = false;
    bool settings_dirty_ = false;
    double settings_changed_ms_ = 0.0;
    double now_ms_ = 0.0;
    std::uint32_t last_bar_ = ~0u;
    std::string next_bar_word_; // the next bar line (BAR 031), made ahead (issue #150)
    bool was_playing_ = false;
    VisualsRenderer::Scene last_scene_;
    std::uint64_t updates_ = 0;
    std::uint64_t ticks_ = 0;
    // The words' sources.
    std::vector<ui::KeyChip> last_keys_;
    std::uint64_t notes_seen_ = 0;
    std::vector<std::uint16_t> last_voices_;
    std::uint64_t words_revision_ = 0;
};

} // namespace pun::app
