// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The VISUALS block (ADR 0076; issue #89): a monochrome GIF seen through a
// 1 px mask that the music lights, in the two side columns (left: the
// tracks' left output channel; right: their right channel, ADR 0201) and
// full-screen (VIS, F11: the left half L, the right half R).
//
// This is the JUCE-free part, unit tested: the settings and the VIS strip's
// actions, the tempo-synced frame index, the mask (a colour layer per track
// across the full width, filling with its level; note bands, beat sparks,
// the step line, the 1 px grid) and the
// three looks, computed per pixel exactly as the GPU shader does (the CPU
// path renders snapshots and --no-opengl), the safety caps (NO STROBE, GIF
// SLOWED, the GPU budget), the track words (scrolling note lines) and the
// strip's layout. The app (app/src/ui/Visuals) decodes GIFs off the message
// and GL threads, uploads one texture per frame once and draws the areas
// with the shader.

#include <pun/ui/frame_layout.hpp>
#include <pun/ui/gif_decoder.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui::visuals {

// ---------------------------------------------------------------------------
// Settings (0076: the defaults for a new set)

enum class Look : std::uint8_t { one_bit, crt, block };
enum class Rate : std::uint8_t { half, one, two };         // frames per 1/16: x1/2, x1, x2
enum class ColourSource : std::uint8_t { track, mono, palette };

inline constexpr int default_slots = 10;                    // GIF 01-10 (only 01 exists so far)
inline constexpr float ceiling_side = 0.45f;                // the side columns' brightness ceiling
inline constexpr float ceiling_full = 0.70f;                // full-screen
inline constexpr float ceiling_calm = 0.20f;                // CALM, anywhere
inline constexpr int intensity_steps = 10;                  // 10% each

struct Settings {
    int slot = 0;                   // 0-9: a default GIF; -1: a loaded file (`path`)
    std::string path;               // the loaded GIF (slot -1)
    Look look = Look::one_bit;
    Rate rate = Rate::one;
    int intensity = 6;              // 1-10 (60%)
    ColourSource colour = ColourSource::track;
    bool calm = false;
    bool on = true;
    friend bool operator==(const Settings&, const Settings&) = default;
};

[[nodiscard]] std::string_view look_name(Look look) noexcept;     // 1-BIT, CRT, BLOCK
[[nodiscard]] std::string_view rate_name(Rate rate) noexcept;     // "\xc3\x97\xc2\xbd" etc. (x1/2, x1, x2)
[[nodiscard]] std::string_view colour_name(ColourSource c) noexcept; // TRACK, MONO, PALETTE
// A default GIF's name in the strip and the picker: "GIF 01" .. "GIF 10".
[[nodiscard]] std::string slot_name(int slot);
// The picker's last row: a file from disk.
inline constexpr std::string_view load_gif_word = "LOAD GIF...";
[[nodiscard]] std::optional<Look> parse_look(std::string_view s) noexcept;     // 1bit, crt, block
[[nodiscard]] std::optional<Rate> parse_rate(std::string_view s) noexcept;     // half, one, two
[[nodiscard]] std::optional<ColourSource> parse_colour(std::string_view s) noexcept; // track, mono, palette
[[nodiscard]] std::string_view look_key(Look look) noexcept;
[[nodiscard]] std::string_view rate_key(Rate rate) noexcept;
[[nodiscard]] std::string_view colour_key(ColourSource c) noexcept;

// The brightness the GIF is drawn at: the ceiling (45% in the columns, 70%
// full-screen, 20% with CALM) times the intensity.
[[nodiscard]] float brightness(const Settings& settings, bool fullscreen) noexcept;

// ---------------------------------------------------------------------------
// The frame rate, synced to the tempo (0076): one frame per 1/16 times the
// rate; CALM runs at a quarter. GIF SLOWED holds frames (a divisor).

[[nodiscard]] double rate_factor(Rate rate, bool calm) noexcept;
[[nodiscard]] double frames_per_second(double bpm, Rate rate, bool calm) noexcept;

// GIF SLOWED (NO STROBE): the smallest divisor (1, 2, 4 ... 64) that keeps a
// GIF's own flashes (gif::Frames::flash) at 3 a second or fewer at this
// frame rate. 1: the GIF passes as it is.
inline constexpr int max_flashes_per_second = 3;
[[nodiscard]] int slow_divisor(const std::vector<bool>& flash, double fps) noexcept;

// The frame at a transport position: the 1/16 steps so far times the rate,
// held `divisor` steps each, looping. PLAY starts at 0 on the bar, so the
// GIF restarts at frame 1 there.
[[nodiscard]] std::size_t frame_index(double song_beats, Rate rate, bool calm, int divisor, std::size_t frames) noexcept;

// Holds the last frame while stopped (0076: "when stopped, the frame holds").
class FrameClock {
public:
    std::size_t frame(bool playing, double song_beats, Rate rate, bool calm, int divisor, std::size_t frames) noexcept;
    void reset() noexcept { held_ = 0; }

private:
    std::size_t held_ = 0;
};

// ---------------------------------------------------------------------------
// The mask: what lights which pixel. Computed per pixel on the GPU (the same
// formulas, in the shader) and by mask_value() here.

inline constexpr int layers_max = 16; // one layer per track (0052: up to 16)
inline constexpr int bands_max = 8;

// ADR 0201: each track is one layer across the area's full width, filling
// from the bottom to its level (times the per-column jitter, shared by the
// layers); where layers overlap their colours add (clamped).
struct Mask {
    int layers = 1;                               // layers, one per track in the TRACKS row's order
    std::array<float, layers_max> level{};        // each layer's fill, 0-1 (from the bottom)
    std::array<std::uint8_t, layers_max> colour{}; // each layer's track colour (0-7)
    int bands = 0;                              // note bands lit
    std::array<float, bands_max> band_y{};      // each band's centre, 0 top - 1 bottom
    float spark = 0.0f;                         // beat sparks: the share of pixels lit (falls in 1/16 steps)
    float spark_seed = 0.0f;                    // 0-288: which pixels, per beat
    float seed = 0.0f;                          // 0-288: the bars' 1 px jitter, per 1/16
    float step_y = -1.0f;                       // the 1/16 step line (0-1), or -1
    float rest = 0.0f;                          // idle: the GIF faintly on the grid's lit pixels
    friend bool operator==(const Mask&, const Mask&) = default;
};

// A hash of three whole numbers in [0, 1), exact in 32-bit floats (the
// shader computes the same value): x -> (34x + 1)x mod 289, three rounds.
[[nodiscard]] float hash289(float a, float b, float c) noexcept;
// The 4 x 4 ordered dither threshold at a pixel, 0-15/16 (1-BIT).
[[nodiscard]] float bayer4(int x, int y) noexcept;
// The 1 px grid: every other pixel at 40%.
inline constexpr float grid_dim = 0.4f;

// The band's half height in px for an area `h` tall.
[[nodiscard]] int band_half(int h) noexcept;

// One pixel's mask: 1 (lit, on the grid), 0.4 (lit, off the grid), `rest`
// (unlit, on the grid) or 0. x, y: in the area (0, 0 top left), w x h its
// size; gx, gy: in the frame (the grid and the sparks are the frame's, so
// full-screen's halves meet with no seam).
[[nodiscard]] float mask_value(const Mask& m, int x, int y, int w, int h, int gx, int gy) noexcept;
// The layers that cover a pixel (bit i: layer i), x, y in the area.
[[nodiscard]] std::uint32_t layers_at(const Mask& m, int x, int y, int h) noexcept;

// About how much of the area is lit, 0-1 (the highest layer at its mean
// jitter, the bands, the sparks, the step line): what NO STROBE limits.
[[nodiscard]] float lit_fraction(const Mask& m, int h) noexcept;
// The mask with its layers and sparks scaled by `k` (NO STROBE holding a rise).
[[nodiscard]] Mask scaled(Mask m, float k) noexcept;

// ---------------------------------------------------------------------------
// Looks and the picture

// Where a covering picture sits across its area when it is wider than the
// area: its left edge on the area's left, centred, or its right edge on the
// area's right (the IN / OUT columns anchor outward, 0154).
enum class Anchor { left, centre, right };
// The GIF covers the area (filled, cropped). The horizontal crop follows
// `anchor`; the vertical crop is always centred.
[[nodiscard]] Rect cover(int gif_w, int gif_h, const Rect& target, Anchor anchor = Anchor::centre) noexcept;
// BLOCK's cell: a sixteenth of the area's width, at least 4 px.
[[nodiscard]] int block_size(int area_w) noexcept;
// A pixel's brightness from the GIF, 0-1, for a look: 1-BIT dithers to 0 or
// 1, CRT quantises to 4 levels with the previous frame's afterglow at 40%
// (a cut, not a fade) and every third row a scanline at 25%, BLOCK
// quantises to 4 levels (its sampling is coarse: block_sample()).
[[nodiscard]] float shade(Look look, std::uint8_t lum, std::uint8_t prev_lum, int gx, int gy) noexcept;
// BLOCK: the frame pixel a block samples at (its centre), shifted half a
// block on every other note hit.
[[nodiscard]] int block_sample(int g, int origin, int block, int shift) noexcept;

// The colours (0076: monochrome, tinted green, lavender or the track
// colour; never red). 0xRRGGBB.
inline constexpr std::uint32_t background_rgb = 0x0a031au;
inline constexpr std::uint32_t green_rgb = 0x00ff55u;
inline constexpr std::uint32_t lavender_rgb = 0xede6ffu;
inline constexpr std::array<std::uint32_t, 8> track_rgb{0x00e5ffu, 0xff8a00u, 0x4f8bffu, 0xffe600u,
                                                        0xa77bffu, 0xd8b27au, 0x00b39bu, 0xff6ec7u};
// PALETTE (0201): lavender shades by track order.
inline constexpr std::array<std::uint32_t, 8> palette_rgb{0xede6ffu, 0xb9a3ffu, 0x8f7ae6u, 0xd9ccffu,
                                                          0xa58fefu, 0xc6b5f7u, 0x7d6bd6u, 0xe3d9ffu};
// A layer's tint: TRACK its track colour, MONO green, PALETTE the lavender
// shade of its place (`index`) in the row.
[[nodiscard]] std::uint32_t layer_rgb(ColourSource source, std::uint8_t track_colour, int index) noexcept;
// What lights where no layer does (the note bands, sparks, step line, the
// idle rest): green with MONO, lavender otherwise.
[[nodiscard]] std::uint32_t accent_rgb(ColourSource source) noexcept;

// One area to draw: where, the GIF's cover, the mask and the look.
struct Area {
    Rect area;             // in the frame
    Rect image;            // the GIF's cover rectangle, in the frame
    Mask mask;
    Look look = Look::one_bit;
    ColourSource colour = ColourSource::track;
    int block = 15;        // BLOCK's cell
    int shift = 0;         // BLOCK: 0 or 1
    float brightness = 0.27f;
    friend bool operator==(const Area&, const Area&) = default;
};

// The CPU path (snapshots, --no-opengl): an area's pixels as 0xFFRRGGBB,
// row by row (`stride` pixels apart). `frames` may be null (no GIF: dark).
// A pixel is the background plus (the sum of the tints of the layers
// covering it, or the accent) minus the background, times the GIF's shade,
// the mask and the brightness; each channel clamped (0201).
void render(const gif::Frames* frames, std::size_t frame, std::size_t prev_frame, const Area& area,
            std::uint32_t* pixels, int stride);

// Full-screen (0201): the window's left half shows L, the right half R.
struct Halves {
    Rect left;
    Rect right;
};
[[nodiscard]] Halves fullscreen_halves(const Rect& window) noexcept;

// ---------------------------------------------------------------------------
// Safety

// NO STROBE (0076): at most 3 flashes a second over more than 25% of an
// area. A flash is the lit share rising more than 25% of the area over its
// lowest point in the last half second; a fourth within a second is held to
// that point + 25%.
class StrobeGuard {
public:
    static constexpr float flash_rise = 0.25f;
    static constexpr double window_ms = 1000.0;
    static constexpr double trough_ms = 500.0;
    // The lit share allowed now (<= wanted).
    float admit(float wanted, double now_ms);
    [[nodiscard]] std::size_t flashes_in_window(double now_ms) const;

private:
    std::deque<std::pair<double, float>> shown_; // the shares shown, the last trough_ms
    std::deque<double> flashes_;
    bool high_ = false;
    float base_ = 0.0f;
};

// The GPU budget (0076): the visuals get 3 ms of GPU a frame. Two late
// frames within a second step them down (60 > 30 > 15 updates a second >
// frozen); 4 clean seconds step them back up.
class GpuBudget {
public:
    enum class Level : std::uint8_t { full, half, quarter, frozen };
    static constexpr double budget_ms = 3.0;
    static constexpr double recover_ms = 4000.0;
    void report(double gpu_ms, double now_ms);
    // Whether the visuals update this display frame (and then counts it).
    [[nodiscard]] bool due(double now_ms);
    [[nodiscard]] Level level() const noexcept { return level_; }
    [[nodiscard]] double interval_ms() const noexcept;
    void set_level(Level level, double now_ms) noexcept; // the demo

private:
    Level level_ = Level::full;
    double last_late_ms_ = -1e12;
    double clean_since_ms_ = 0.0;
    double last_update_ms_ = -1e12;
    bool started_ = false;
};

// ---------------------------------------------------------------------------
// The feed: the view state into the two masks (left: each track's left
// output channel and the KEYS' bands; right: the right channel and the
// notes sounding). ADR 0201: live input no longer drives them.

// A level (peak, linear) as a bar's fill: -48 dB empty, 0 dB full.
[[nodiscard]] float level_fill(float peak) noexcept;
// A note as a band's centre: C0 (24) at the bottom, C6 (96) at the top.
[[nodiscard]] float note_y(int note) noexcept;

struct FeedInput {
    const ViewState* state = nullptr;
    std::span<const std::size_t> lanes;          // the engine track of each layer, in the row's order
    std::span<const std::uint8_t> lane_colours;  // each layer's track colour (0-7)
    std::span<const KeyChip> keys;               // the notes held at the input (KEYS)
    int velocity = 100;                          // the last one's
    double now_ms = 0.0;
    bool calm = false;                           // the masks update on the bar only
};

class Feed {
public:
    void update(const FeedInput& in);
    [[nodiscard]] const Mask& left() const noexcept { return in_; }
    [[nodiscard]] const Mask& right() const noexcept { return out_; }
    // Note hits so far (BLOCK's shift: every other one).
    [[nodiscard]] std::uint64_t hits() const noexcept { return hits_; }

private:
    Mask in_;
    Mask out_;
    float keys_level_ = 0.0f;
    double keys_release_ms_ = -1.0;
    std::size_t keys_held_ = 0;
    std::uint64_t beat_key_ = ~0ull;
    double spark_ms_ = -1e12;
    std::uint64_t spark_count_ = 0;
    std::uint32_t calm_bar_ = ~0u;
    bool first_ = true;
    std::uint64_t hits_ = 0;
    std::uint64_t notes_seen_ = 0;
};

// ---------------------------------------------------------------------------
// The track words (0076): scrolling terminal lines of the notes in and out,
// top left in each area. A line enters per 1/8 (queued lines wait their
// turn; the oldest waiting goes when too many wait).

[[nodiscard]] std::string key_line(int note, int velocity, bool computer);           // IN KEYS C3 V100
[[nodiscard]] std::string note_line(int track_number, std::string_view name, int note, int velocity); // T2 BASS  F#1 V090
[[nodiscard]] std::string input_line(int track_number, std::string_view name, float peak);           // IN T4 VOX   -12
[[nodiscard]] std::string bar_line(std::uint32_t bar);                                // BAR 013

class NoteLines {
public:
    static constexpr std::size_t capacity = 12; // lines shown at most
    static constexpr std::size_t waiting_max = 8;
    void push(std::string line);
    // A waiting line enters once a 1/8 has passed since the last one did.
    // True when the lines changed.
    bool step(double now_ms, double eighth_ms);
    [[nodiscard]] const std::deque<std::string>& lines() const noexcept { return lines_; }
    [[nodiscard]] std::size_t waiting() const noexcept { return waiting_.size(); }
    void clear() noexcept;

private:
    std::deque<std::string> lines_;
    std::deque<std::string> waiting_;
    double last_ms_ = -1e12;
};

// ---------------------------------------------------------------------------
// The VIS strip (hold VIS, or Shift+F11): the top bar becomes the strip.

enum class VisPart : std::uint8_t {
    label,       // VISUALS
    gif_prev,
    gif,         // the GIF's name; a tap opens the picker
    gif_next,
    look_1bit,
    look_crt,
    look_block,
    rate_half,
    rate_one,
    rate_two,
    intensity,   // 10 segments
    colour_track,
    colour_mono,
    colour_palette,
    calm,
    on,
    done,
    count
};
inline constexpr std::size_t vis_part_count = static_cast<std::size_t>(VisPart::count);

struct VisStripLayout {
    std::array<Rect, vis_part_count> parts{};
    bool compact = false;
    int segment = 14;      // an intensity segment's width (2 px apart); the percentage follows them
    int segment_gap = 2;
    [[nodiscard]] const Rect& operator[](VisPart p) const noexcept { return parts[static_cast<std::size_t>(p)]; }
};
// The strip from x = 0 up to `right` (PANIC's left edge stays the bar's).
[[nodiscard]] VisStripLayout layout_vis_strip(int right) noexcept;
// The intensity (1-10) a tap at x picks in the intensity part.
[[nodiscard]] int intensity_at(const VisStripLayout& layout, int x) noexcept;
// The intensity part's segment n (1-10).
[[nodiscard]] Rect intensity_segment(const VisStripLayout& layout, int n) noexcept;
// The picker: rows of 30 px opening downward from the GIF part.
inline constexpr int picker_row = 30;
[[nodiscard]] Rect picker_rect(const Rect& gif_part, std::size_t rows, int window_h) noexcept;

// ---------------------------------------------------------------------------
// Actions: every strip part is mappable (MIDI learn), plus a few for mapping
// files (GIF 1-10, cycles).

struct VisAction {
    enum class Kind : std::uint8_t {
        on, gif_prev, gif_next, gif_slot, look, look_set, rate, rate_set, colour, colour_set, calm, intensity, strip
    };
    Kind kind = Kind::on;
    int arg = 0; // gif_slot: 0-9; look_set / rate_set / colour_set: the value
    friend bool operator==(const VisAction&, const VisAction&) = default;
};
[[nodiscard]] std::optional<VisAction> parse_action(std::string_view name);
[[nodiscard]] std::string action_name(const VisAction& action);
[[nodiscard]] bool is_value_action(std::string_view name); // vis_intensity
// The action a strip part performs (none for the label, the GIF name, DONE).
[[nodiscard]] std::optional<VisAction> part_action(VisPart part);

// The GIFs to pick from: the default slots that exist, then the files loaded.
struct GifChoice {
    int slot = 0;          // 0-9, or -1 for `path`
    std::string path;
    friend bool operator==(const GifChoice&, const GifChoice&) = default;
};

// The settings and what changes them. GIF and LOOK changes made while
// playing land on the next bar line (0076: "on a bar line only"); the rest
// at once. CALM: a press latches; held 500 ms or more, its release lets go.
class Control {
public:
    static constexpr double calm_hold_ms = 500.0;
    explicit Control(Settings settings = {}) : settings_(std::move(settings)) {}

    void set_available(std::array<bool, default_slots> slots) noexcept { available_ = slots; }
    [[nodiscard]] const std::array<bool, default_slots>& available() const noexcept { return available_; }
    void add_loaded(const std::string& path);          // a GIF the user loaded (newest last, no repeats)
    [[nodiscard]] const std::vector<std::string>& loaded() const noexcept { return loaded_; }
    [[nodiscard]] std::vector<GifChoice> choices() const;

    // True when the settings (or what is pending) changed.
    bool apply(const VisAction& action, bool pressed, float value, double now_ms, bool playing);
    // Picks a GIF (the picker, a loaded file). Waits for the bar when playing.
    bool pick(const GifChoice& choice, bool playing);
    // A bar line (or the transport stopped): the pending change lands.
    bool bar();
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
    [[nodiscard]] const std::optional<Settings>& pending() const noexcept { return pending_; }
    // What the strip shows: the pending choice if there is one.
    [[nodiscard]] const Settings& shown() const noexcept { return pending_ ? *pending_ : settings_; }
    void set(Settings settings) { settings_ = std::move(settings); pending_.reset(); }

private:
    Settings& target(bool playing);
    Settings settings_;
    std::optional<Settings> pending_;
    std::array<bool, default_slots> available_{};
    std::vector<std::string> loaded_;
    double calm_down_ms_ = -1.0;
};

// ---------------------------------------------------------------------------
// Debug (--demo-visuals=<state>): music in the view state, the KEYS held,
// and the block's own state.

struct Demo {
    std::string name;
    Look look = Look::one_bit;
    ColourSource colour = ColourSource::track;
    bool calm = false;
    bool keys = true;           // notes held at the input (the left side)
    bool playing = true;
    bool strip = false;         // the VIS strip open
    bool picker = false;        // ... with the picker
    bool no_gif = false;        // no GIF loaded
    bool slowed = false;        // GIF SLOWED
    bool frozen = false;        // the GPU budget frozen (VIS paused)
    bool too_big = false;       // a refused file's message
    bool off = false;           // visuals OFF (the columns stay, dark)
    int tracks = 6;             // tracks playing (sixteen: 16)
};
// idle, playing, sixteen, in, calm, crt, block, mono, palette, strip, picker,
// nogif, slowed, frozen, toobig, off.
[[nodiscard]] std::optional<Demo> parse_demo(std::string_view name);
// The view state: 6 tracks playing (levels, clip notes, playheads), a live
// input on track 4, the transport at 120 BPM, from the time.
void demo_state(ViewState& state, const Demo& demo, double now_ms);
// The KEYS held for the demo (a chord stepping each beat).
[[nodiscard]] KeysView demo_keys(const Demo& demo, double now_ms);

} // namespace pun::ui::visuals
