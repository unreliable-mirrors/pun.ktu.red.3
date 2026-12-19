// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/visuals.hpp>

#include <pun/ui/note_name.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pun::ui::visuals {

// ---------------------------------------------------------------------------
// Settings

std::string slot_name(int slot)
{
    char b[16];
    std::snprintf(b, sizeof b, "GIF %02d", slot + 1);
    return b;
}

std::string_view look_name(Look look) noexcept
{
    switch (look) {
    case Look::one_bit: return "1-BIT";
    case Look::crt: return "CRT";
    case Look::block: return "BLOCK";
    }
    return "1-BIT";
}

std::string_view rate_name(Rate rate) noexcept
{
    switch (rate) {
    case Rate::half: return "\xc3\x97\xc2\xbd";
    case Rate::one: return "\xc3\x97" "1";
    case Rate::two: return "\xc3\x97" "2";
    }
    return "\xc3\x97" "1";
}

std::string_view colour_name(ColourSource c) noexcept
{
    switch (c) {
    case ColourSource::track: return "TRACK";
    case ColourSource::mono: return "MONO";
    case ColourSource::palette: return "PALETTE";
    }
    return "TRACK";
}

std::string_view look_key(Look look) noexcept
{
    switch (look) {
    case Look::one_bit: return "1bit";
    case Look::crt: return "crt";
    case Look::block: return "block";
    }
    return "1bit";
}

std::string_view rate_key(Rate rate) noexcept
{
    switch (rate) {
    case Rate::half: return "half";
    case Rate::one: return "one";
    case Rate::two: return "two";
    }
    return "one";
}

std::string_view colour_key(ColourSource c) noexcept
{
    switch (c) {
    case ColourSource::track: return "track";
    case ColourSource::mono: return "mono";
    case ColourSource::palette: return "palette";
    }
    return "track";
}

std::optional<Look> parse_look(std::string_view s) noexcept
{
    for (const auto l : {Look::one_bit, Look::crt, Look::block}) {
        if (s == look_key(l)) {
            return l;
        }
    }
    return std::nullopt;
}

std::optional<Rate> parse_rate(std::string_view s) noexcept
{
    for (const auto r : {Rate::half, Rate::one, Rate::two}) {
        if (s == rate_key(r)) {
            return r;
        }
    }
    return std::nullopt;
}

std::optional<ColourSource> parse_colour(std::string_view s) noexcept
{
    for (const auto c : {ColourSource::track, ColourSource::mono, ColourSource::palette}) {
        if (s == colour_key(c)) {
            return c;
        }
    }
    return std::nullopt;
}

float brightness(const Settings& settings, bool fullscreen) noexcept
{
    const float ceiling = settings.calm ? ceiling_calm : (fullscreen ? ceiling_full : ceiling_side);
    return ceiling * static_cast<float>(std::clamp(settings.intensity, 1, intensity_steps)) /
           static_cast<float>(intensity_steps);
}

// ---------------------------------------------------------------------------
// The frame rate

double rate_factor(Rate rate, bool calm) noexcept
{
    const double f = rate == Rate::half ? 0.5 : rate == Rate::two ? 2.0 : 1.0;
    return calm ? f * 0.25 : f;
}

double frames_per_second(double bpm, Rate rate, bool calm) noexcept
{
    return std::max(1.0, bpm) / 60.0 * 4.0 * rate_factor(rate, calm);
}

int slow_divisor(const std::vector<bool>& flash, double fps) noexcept
{
    const std::size_t n = flash.size();
    const auto flashes = static_cast<std::size_t>(std::count(flash.begin(), flash.end(), true));
    if (n < 2 || flashes == 0) {
        return 1;
    }
    for (int d = 1; d <= 64; d *= 2) {
        const double shown = fps / d;
        const auto window = static_cast<std::size_t>(std::max(1.0, std::ceil(shown - 1e-9)));
        std::size_t worst = 0;
        if (window >= n) {
            worst = static_cast<std::size_t>(std::ceil(static_cast<double>(flashes) * static_cast<double>(window) /
                                                       static_cast<double>(n)));
        } else {
            std::size_t count = 0;
            for (std::size_t i = 0; i < window; ++i) {
                count += flash[i] ? 1 : 0;
            }
            worst = count;
            for (std::size_t s = 1; s < n; ++s) {
                count -= flash[s - 1] ? 1 : 0;
                count += flash[(s + window - 1) % n] ? 1 : 0;
                worst = std::max(worst, count);
            }
        }
        if (worst <= static_cast<std::size_t>(max_flashes_per_second)) {
            return d;
        }
    }
    return 64;
}

std::size_t frame_index(double song_beats, Rate rate, bool calm, int divisor, std::size_t frames) noexcept
{
    if (frames == 0) {
        return 0;
    }
    const double steps = std::floor(std::max(0.0, song_beats) * 4.0 * rate_factor(rate, calm) + 1e-9);
    const auto s = static_cast<std::uint64_t>(steps) / static_cast<std::uint64_t>(std::max(1, divisor));
    return static_cast<std::size_t>(s % frames);
}

std::size_t FrameClock::frame(bool playing, double song_beats, Rate rate, bool calm, int divisor, std::size_t frames) noexcept
{
    if (frames == 0) {
        held_ = 0;
        return 0;
    }
    if (playing) {
        held_ = frame_index(song_beats, rate, calm, divisor, frames);
    }
    return held_ % frames;
}

// ---------------------------------------------------------------------------
// The mask

namespace {

float perm(float x) noexcept
{
    return std::fmod((x * 34.0f + 1.0f) * x, 289.0f);
}

float b2(int x, int y) noexcept
{
    const float v = 0.5f * static_cast<float>(x) + 0.75f * static_cast<float>(y * y);
    return v - std::floor(v);
}

int floor_div(int a, int b) noexcept
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

} // namespace

float hash289(float a, float b, float c) noexcept
{
    float h = perm(std::fmod(a, 289.0f));
    h = perm(h + std::fmod(b, 289.0f));
    h = perm(h + std::fmod(c, 289.0f));
    return h / 289.0f;
}

float bayer4(int x, int y) noexcept
{
    x &= 3;
    y &= 3;
    return b2(x / 2, y / 2) * 0.25f + b2(x, y);
}

int band_half(int h) noexcept
{
    return std::max(1, h / 96);
}

std::uint32_t layers_at(const Mask& m, int x, int y, int h) noexcept
{
    if (h <= 0) {
        return 0;
    }
    const int layers = std::clamp(m.layers, 1, layers_max);
    const float jitter = 0.6f + 0.4f * hash289(static_cast<float>(x), m.seed, 7.0f);
    const float jh = jitter * static_cast<float>(h);
    const float up = static_cast<float>(h - 1 - y);
    std::uint32_t bits = 0;
    for (int i = 0; i < layers; ++i) {
        if (up < m.level[static_cast<std::size_t>(i)] * jh) {
            bits |= 1u << i;
        }
    }
    return bits;
}

namespace {

// The mask at a pixel given the layers covering it.
float mask_with(const Mask& m, std::uint32_t layer_bits, int y, int h, int gx, int gy) noexcept
{
    bool lit = layer_bits != 0;
    if (!lit) {
        const int half = band_half(h);
        for (int i = 0; i < std::min(m.bands, bands_max); ++i) {
            const int centre = static_cast<int>(std::floor(m.band_y[static_cast<std::size_t>(i)] * static_cast<float>(h)));
            if (std::abs(y - centre) <= half) {
                lit = true;
                break;
            }
        }
    }
    if (!lit && m.spark > 0.0f && hash289(static_cast<float>(gx), static_cast<float>(gy), m.spark_seed) < m.spark) {
        lit = true;
    }
    if (!lit && m.step_y >= 0.0f && y == static_cast<int>(std::floor(m.step_y * static_cast<float>(h)))) {
        lit = true;
    }
    const bool on_grid = ((gx + gy) & 1) == 0;
    if (lit) {
        return on_grid ? 1.0f : grid_dim;
    }
    return on_grid ? m.rest : 0.0f;
}

} // namespace

float mask_value(const Mask& m, int x, int y, int w, int h, int gx, int gy) noexcept
{
    if (w <= 0 || h <= 0) {
        return 0.0f;
    }
    return mask_with(m, layers_at(m, x, y, h), y, h, gx, gy);
}

float lit_fraction(const Mask& m, int h) noexcept
{
    // The layers share the jitter, so what they light together is the
    // highest one's fill.
    const int layers = std::clamp(m.layers, 1, layers_max);
    float bars = 0.0f;
    for (int i = 0; i < layers; ++i) {
        bars = std::max(bars, m.level[static_cast<std::size_t>(i)]);
    }
    bars *= 0.8f;
    const float hh = static_cast<float>(std::max(1, h));
    const float bands = static_cast<float>(std::min(m.bands, bands_max) * (2 * band_half(h) + 1)) / hh;
    const float step = m.step_y >= 0.0f ? 1.0f / hh : 0.0f;
    return std::clamp(bars + bands + m.spark + step, 0.0f, 1.0f);
}

Mask scaled(Mask m, float k) noexcept
{
    k = std::clamp(k, 0.0f, 1.0f);
    for (auto& l : m.level) {
        l *= k;
    }
    m.spark *= k;
    return m;
}

// ---------------------------------------------------------------------------
// Looks and the picture

Rect cover(int gif_w, int gif_h, const Rect& target, Anchor anchor) noexcept
{
    if (gif_w <= 0 || gif_h <= 0 || target.empty()) {
        return target;
    }
    const double s = std::max(static_cast<double>(target.w) / gif_w, static_cast<double>(target.h) / gif_h);
    const int w = static_cast<int>(std::ceil(gif_w * s - 1e-9));
    const int h = static_cast<int>(std::ceil(gif_h * s - 1e-9));
    int x = target.x + (target.w - w) / 2;
    if (anchor == Anchor::left) {
        x = target.x;
    } else if (anchor == Anchor::right) {
        x = target.x + target.w - w;
    }
    return {x, target.y + (target.h - h) / 2, w, h};
}

int block_size(int area_w) noexcept
{
    return std::max(4, static_cast<int>(std::lround(area_w / 16.0)));
}

float shade(Look look, std::uint8_t lum, std::uint8_t prev_lum, int gx, int gy) noexcept
{
    const float l = static_cast<float>(lum) / 255.0f;
    switch (look) {
    case Look::one_bit: return l > bayer4(gx, gy) + 1.0f / 32.0f ? 1.0f : 0.0f;
    case Look::crt: {
        const float q = std::floor(l * 4.0f + 0.5f) / 4.0f;
        const float p = std::floor(static_cast<float>(prev_lum) / 255.0f * 4.0f + 0.5f) / 4.0f * 0.4f;
        float v = std::max(q, p);
        if (((gy % 3) + 3) % 3 == 2) {
            v *= 0.25f;
        }
        return v;
    }
    case Look::block: return std::floor(l * 4.0f + 0.5f) / 4.0f;
    }
    return 0.0f;
}

int block_sample(int g, int origin, int block, int shift) noexcept
{
    block = std::max(1, block);
    const int off = shift != 0 ? block / 2 : 0;
    return origin + floor_div(g - origin + off, block) * block + block / 2 - off;
}

std::uint32_t layer_rgb(ColourSource source, std::uint8_t track_colour, int index) noexcept
{
    switch (source) {
    case ColourSource::mono: return green_rgb;
    case ColourSource::palette: return palette_rgb[static_cast<std::size_t>(std::max(0, index)) % palette_rgb.size()];
    case ColourSource::track: break;
    }
    return track_rgb[track_colour % track_rgb.size()];
}

std::uint32_t accent_rgb(ColourSource source) noexcept
{
    return source == ColourSource::mono ? green_rgb : lavender_rgb;
}

Halves fullscreen_halves(const Rect& window) noexcept
{
    const int lw = window.w / 2;
    return {{window.x, window.y, lw, window.h}, {window.x + lw, window.y, window.w - lw, window.h}};
}

void render(const gif::Frames* frames, std::size_t frame, std::size_t prev_frame, const Area& a, std::uint32_t* pixels,
            int stride)
{
    const int w = a.area.w;
    const int h = a.area.h;
    if (w <= 0 || h <= 0 || pixels == nullptr) {
        return;
    }
    const bool have = frames != nullptr && !frames->empty() && !a.image.empty();
    const std::vector<std::uint8_t>* cur = nullptr;
    const std::vector<std::uint8_t>* prev = nullptr;
    if (have) {
        cur = &frames->frames[frame % frames->count()];
        prev = &frames->frames[prev_frame % frames->count()];
    }
    const int layers = std::clamp(a.mask.layers, 1, layers_max);
    const auto bg = background_rgb;
    const auto channel = [](std::uint32_t c, int shift) { return static_cast<float>((c >> shift) & 0xFFu); };
    // Each layer's tint, per channel (0-255), and the accent.
    std::array<std::array<float, 3>, layers_max> tint{};
    for (int i = 0; i < layers; ++i) {
        const auto rgb = layer_rgb(a.colour, a.mask.colour[static_cast<std::size_t>(i)], i);
        tint[static_cast<std::size_t>(i)] = {channel(rgb, 16), channel(rgb, 8), channel(rgb, 0)};
    }
    const auto accent = accent_rgb(a.colour);
    const std::array<float, 3> accent_c{channel(accent, 16), channel(accent, 8), channel(accent, 0)};
    const std::array<float, 3> bg_c{channel(bg, 16), channel(bg, 8), channel(bg, 0)};
    for (int y = 0; y < h; ++y) {
        auto* row = pixels + static_cast<std::ptrdiff_t>(y) * stride;
        const int gy = a.area.y + y;
        for (int x = 0; x < w; ++x) {
            const int gx = a.area.x + x;
            const std::uint32_t bits = layers_at(a.mask, x, y, h);
            const float m = mask_with(a.mask, bits, y, h, gx, gy);
            float v = 0.0f;
            if (m > 0.0f && have) {
                int sx = gx;
                int sy = gy;
                if (a.look == Look::block) {
                    sx = block_sample(gx, a.image.x, a.block, a.shift);
                    sy = block_sample(gy, a.image.y, a.block, a.shift);
                }
                const int px = std::clamp(static_cast<int>(std::floor((static_cast<float>(sx - a.image.x) + 0.5f) /
                                                                      static_cast<float>(a.image.w) *
                                                                      static_cast<float>(frames->width))),
                                          0, frames->width - 1);
                const int py = std::clamp(static_cast<int>(std::floor((static_cast<float>(sy - a.image.y) + 0.5f) /
                                                                      static_cast<float>(a.image.h) *
                                                                      static_cast<float>(frames->height))),
                                          0, frames->height - 1);
                const std::size_t i = static_cast<std::size_t>(py) * static_cast<std::size_t>(frames->width) +
                                      static_cast<std::size_t>(px);
                v = shade(a.look, (*cur)[i], (*prev)[i], gx, gy);
            }
            const float k = v * m * a.brightness;
            if (k <= 0.0f) {
                row[x] = 0xFF000000u | bg;
                continue;
            }
            // The layers add: the sum of the tints covering the pixel (the
            // accent where none does), clamped per channel.
            std::array<float, 3> sum{};
            if (bits == 0) {
                sum = accent_c;
            } else {
                for (int i = 0; i < layers; ++i) {
                    if ((bits >> i) & 1u) {
                        const auto& t = tint[static_cast<std::size_t>(i)];
                        sum[0] += t[0];
                        sum[1] += t[1];
                        sum[2] += t[2];
                    }
                }
            }
            std::uint32_t out = 0xFF000000u;
            for (std::size_t c = 0; c < 3; ++c) {
                const float v8 = bg_c[c] + (sum[c] - bg_c[c]) * k;
                out |= static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(v8)), 0, 255)) << (16 - 8 * c);
            }
            row[x] = out;
        }
    }
}

// ---------------------------------------------------------------------------
// Safety

float StrobeGuard::admit(float wanted, double now_ms)
{
    while (!shown_.empty() && shown_.front().first < now_ms - trough_ms) {
        shown_.pop_front();
    }
    while (!flashes_.empty() && flashes_.front() <= now_ms - window_ms) {
        flashes_.pop_front();
    }
    float trough = wanted;
    for (const auto& s : shown_) {
        trough = std::min(trough, s.second);
    }
    float allowed = wanted;
    if (high_) {
        if (wanted <= base_ + flash_rise * 0.5f) {
            high_ = false; // the flash is over: it fell back
        }
    } else if (wanted - trough > flash_rise) {
        if (flashes_.size() < static_cast<std::size_t>(max_flashes_per_second)) {
            flashes_.push_back(now_ms);
            high_ = true;
            base_ = trough;
        } else {
            allowed = trough + flash_rise; // held: a fourth flash within a second
        }
    }
    shown_.emplace_back(now_ms, allowed);
    return allowed;
}

std::size_t StrobeGuard::flashes_in_window(double now_ms) const
{
    return static_cast<std::size_t>(std::count_if(flashes_.begin(), flashes_.end(),
                                                  [now_ms](double t) { return t > now_ms - window_ms; }));
}

void GpuBudget::report(double gpu_ms, double now_ms)
{
    if (!started_) {
        started_ = true;
        clean_since_ms_ = now_ms;
    }
    if (gpu_ms > budget_ms) {
        if (now_ms - last_late_ms_ <= 1000.0) {
            if (level_ != Level::frozen) {
                level_ = static_cast<Level>(static_cast<int>(level_) + 1);
            }
            last_late_ms_ = -1e12; // the next step down needs two more
        } else {
            last_late_ms_ = now_ms;
        }
        clean_since_ms_ = now_ms;
        return;
    }
    if (level_ != Level::full && now_ms - clean_since_ms_ >= recover_ms) {
        level_ = static_cast<Level>(static_cast<int>(level_) - 1);
        clean_since_ms_ = now_ms;
    }
}

double GpuBudget::interval_ms() const noexcept
{
    switch (level_) {
    case Level::full: return 1000.0 / 60.0;
    case Level::half: return 1000.0 / 30.0;
    case Level::quarter: return 1000.0 / 15.0;
    case Level::frozen: return 1e12;
    }
    return 1000.0 / 60.0;
}

bool GpuBudget::due(double now_ms)
{
    if (!started_) {
        started_ = true;
        clean_since_ms_ = now_ms;
    }
    if (level_ == Level::frozen) {
        // Frozen draws nothing, so nothing is late: after 4 clean seconds it
        // steps back up and tries again.
        if (now_ms - clean_since_ms_ >= recover_ms) {
            level_ = Level::quarter;
            clean_since_ms_ = now_ms;
        } else {
            return false;
        }
    }
    const double interval = interval_ms();
    if (now_ms - last_update_ms_ > interval * 2.0) {
        last_update_ms_ = now_ms; // too far behind (or the first): start again from now
        return true;
    }
    if (now_ms >= last_update_ms_ + interval - 1.0) {
        last_update_ms_ += interval;
        return true;
    }
    return false;
}

void GpuBudget::set_level(Level level, double now_ms) noexcept
{
    level_ = level;
    started_ = true;
    clean_since_ms_ = now_ms + 1e12; // the demo: stays
}

// ---------------------------------------------------------------------------
// The feed

float level_fill(float peak) noexcept
{
    if (!(peak > 0.0f)) {
        return 0.0f;
    }
    const float db = 20.0f * std::log10(peak);
    return std::clamp((db + 48.0f) / 48.0f, 0.0f, 1.0f);
}

float note_y(int note) noexcept
{
    return std::clamp(1.0f - static_cast<float>(note - 24) / 72.0f, 0.02f, 0.98f);
}

void Feed::update(const FeedInput& in)
{
    if (in.state == nullptr) {
        return;
    }
    const auto& s = *in.state;
    const auto& t = s.transport;
    const double bpm = std::max(20.0, t.tempo_bpm);
    const double sixteenth = 60000.0 / bpm / 4.0;
    const double now = in.now_ms;

    // The KEYS: a level from the last velocity, falling in 1/16 steps after
    // the last key lets go (energy falls in steps, 0076).
    const std::size_t held = in.keys.size();
    if (held > keys_held_) {
        hits_ += held - keys_held_;
    }
    if (held > 0) {
        keys_level_ = static_cast<float>(std::clamp(in.velocity, 1, 127)) / 127.0f;
        keys_release_ms_ = -1.0;
    } else if (keys_held_ > 0) {
        keys_release_ms_ = now;
    }
    keys_held_ = held;
    float keys_now = 0.0f;
    if (held > 0) {
        keys_now = keys_level_;
    } else if (keys_release_ms_ >= 0.0) {
        const double k = std::floor((now - keys_release_ms_) / sixteenth);
        keys_now = k < 4.0 ? keys_level_ * static_cast<float>(1.0 - k / 4.0) : 0.0f;
    }
    if (s.notes.count > notes_seen_) {
        hits_ += s.notes.count - notes_seen_;
        notes_seen_ = s.notes.count;
    }

    // Beats light the sparks, falling in 1/16 steps.
    const std::uint64_t beat_key = grid_beat_key(t); // never repeats across a meter change (ADR 0323)
    if (t.playing && beat_key != beat_key_) {
        if (beat_key_ != ~0ull) {
            spark_ms_ = now;
            ++spark_count_;
        }
        beat_key_ = beat_key;
    }
    if (!t.playing) {
        beat_key_ = ~0ull;
    }

    // CALM: the masks change only on the bar line.
    if (in.calm && !first_ && t.bar == calm_bar_) {
        return;
    }
    calm_bar_ = t.bar;
    first_ = false;

    // ADR 0201: a layer per track, the left side from its left output
    // channel, the right side from its right (after Level, Pan, effects and
    // MUTE: the channel_output meter).
    const int layers = std::clamp(static_cast<int>(in.lanes.size()), 1, layers_max);
    Mask mi;
    Mask mo;
    mi.layers = layers;
    mo.layers = layers;
    bool in_active = held > 0 || keys_now > 0.0f;
    bool out_active = false;
    for (int i = 0; i < layers; ++i) {
        const auto layer = static_cast<std::size_t>(i);
        const std::size_t track = layer < in.lanes.size() ? in.lanes[layer] : max_tracks;
        const std::uint8_t colour = layer < in.lane_colours.size() ? in.lane_colours[layer] : static_cast<std::uint8_t>(i % 8);
        mi.colour[layer] = colour;
        mo.colour[layer] = colour;
        if (track >= max_tracks) {
            continue;
        }
        const auto& tv = s.tracks[track];
        mi.level[layer] = level_fill(tv.out_peak[0]);
        mo.level[layer] = level_fill(tv.out_peak[1]);
        in_active = in_active || mi.level[layer] > 0.01f;
        out_active = out_active || mo.level[layer] > 0.01f;
    }
    // Note bands: the keys held (in); the notes sounding (out).
    for (const auto& k : in.keys) {
        if (mi.bands >= bands_max) {
            break;
        }
        mi.band_y[static_cast<std::size_t>(mi.bands++)] = note_y(k.note);
    }
    const auto add_out = [&](int note) {
        const float y = note_y(note);
        for (int i = 0; i < mo.bands; ++i) {
            if (mo.band_y[static_cast<std::size_t>(i)] == y) {
                return;
            }
        }
        if (mo.bands < bands_max) {
            mo.band_y[static_cast<std::size_t>(mo.bands++)] = y;
        }
    };
    for (std::size_t i = 0; i < s.playheads.count && i < s.playheads.shown.size(); ++i) {
        add_out(s.playheads.shown[i].note);
    }
    for (int i = 0; i < layers && mo.bands < bands_max; ++i) {
        const auto layer = static_cast<std::size_t>(i);
        const std::size_t track = layer < in.lanes.size() ? in.lanes[layer] : max_tracks;
        if (track >= max_tracks) {
            continue;
        }
        const auto& tv = s.tracks[track];
        for (int p = 0; p < 128 && mo.bands < bands_max; ++p) {
            if (tv.clip_pitch_on(static_cast<std::uint8_t>(p))) {
                add_out(p);
            }
        }
    }
    // Both sides show the output now (0201): playing, both spark and step.
    out_active = out_active || mo.bands > 0 || t.playing;
    in_active = in_active || t.playing;

    const double since = std::floor((now - spark_ms_) / sixteenth);
    const float spark = since >= 0.0 && since < 4.0 ? 0.12f * static_cast<float>(1.0 - since / 4.0) : 0.0f;
    mo.spark = t.playing ? spark : 0.0f;
    mi.spark = t.playing && in_active ? spark : 0.0f;
    const double step16 = t.playing ? std::floor(std::max(0.0, t.song_beats) * 4.0 + 1e-9) : std::floor(now / sixteenth);
    const float seed = static_cast<float>(std::fmod(step16, 289.0));
    mi.seed = mo.seed = seed;
    mi.spark_seed = mo.spark_seed = static_cast<float>(spark_count_ % 289);
    if (t.playing) {
        const float step_y = static_cast<float>((std::fmod(step16, 16.0) + 0.5) / 16.0);
        mo.step_y = step_y;
        mi.step_y = in_active ? step_y : -1.0f;
    }
    // Idle, the GIF shows faintly on the grid so the column is never a hole.
    mi.rest = in_active ? 0.0f : 0.15f;
    mo.rest = out_active ? 0.0f : 0.15f;
    in_ = mi;
    out_ = mo;
}

// ---------------------------------------------------------------------------
// The track words

namespace {

std::string pad(std::string s, std::size_t n)
{
    if (s.size() > n) {
        s.resize(n);
    }
    s.append(n - s.size(), ' ');
    return s;
}

std::string upper(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

std::string vel(int v)
{
    char buf[8];
    std::snprintf(buf, sizeof buf, "V%03d", std::clamp(v, 0, 127));
    return buf;
}

} // namespace

std::string key_line(int note, int velocity, bool computer)
{
    return std::string("IN ") + (computer ? "KEYS " : "MIDI ") + pad(note_name(note), 3) + " " + vel(velocity);
}

std::string note_line(int track_number, std::string_view name, int note, int velocity)
{
    return "T" + std::to_string(track_number) + " " + pad(upper(name), 5) + " " + pad(note_name(note), 3) + " " +
           vel(velocity);
}

std::string input_line(int track_number, std::string_view name, float peak)
{
    std::string db = "-INF";
    if (peak > 0.0f) {
        db = std::to_string(static_cast<int>(std::lround(std::max(-99.0f, 20.0f * std::log10(peak)))));
    }
    return "IN T" + std::to_string(track_number) + " " + pad(upper(name), 5) + " " + db;
}

std::string bar_line(std::uint32_t bar)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "BAR %03u", static_cast<unsigned>(bar + 1));
    return buf;
}

void NoteLines::push(std::string line)
{
    waiting_.push_back(std::move(line));
    while (waiting_.size() > waiting_max) {
        waiting_.pop_front();
    }
}

bool NoteLines::step(double now_ms, double eighth_ms)
{
    if (waiting_.empty() || now_ms - last_ms_ < eighth_ms - 0.5) {
        return false;
    }
    lines_.push_back(std::move(waiting_.front()));
    waiting_.pop_front();
    while (lines_.size() > capacity) {
        lines_.pop_front();
    }
    last_ms_ = now_ms;
    return true;
}

void NoteLines::clear() noexcept
{
    lines_.clear();
    waiting_.clear();
}

// ---------------------------------------------------------------------------
// The VIS strip

VisStripLayout layout_vis_strip(int right) noexcept
{
    VisStripLayout l;
    // Widths: full, then compact (below the full strip's width).
    struct W {
        int label, arrow, gif, look1, look2, look3, rate, segment, pct, col1, col2, col3, calm, on, done, inner, group;
    };
    constexpr W full{92, 34, 180, 62, 50, 66, 44, 14, 44, 72, 64, 86, 64, 56, 72, 4, 12};
    constexpr W compact{52, 30, 120, 52, 44, 56, 40, 10, 36, 52, 52, 52, 54, 44, 56, 3, 8};
    const auto total = [](const W& w) {
        const int segs = 10 * w.segment + 9 * 2 + w.pct;
        return w.label + w.group + w.arrow + w.inner + w.gif + w.inner + w.arrow + w.group + w.look1 + w.inner +
               w.look2 + w.inner + w.look3 + w.group + 3 * w.rate + 2 * w.inner + w.group + segs + w.group + w.col1 +
               w.inner + w.col2 + w.inner + w.col3 + w.group + w.calm + w.inner + w.on + w.group + w.done + w.group;
    };
    l.compact = total(full) > right;
    const W& w = l.compact ? compact : full;
    l.segment = w.segment;
    l.segment_gap = 2;
    int x = 4;
    const auto put = [&](VisPart p, int width, int gap) {
        l.parts[static_cast<std::size_t>(p)] = Rect{x, 2, width, 44};
        x += width + gap;
    };
    put(VisPart::label, w.label, w.group);
    put(VisPart::gif_prev, w.arrow, w.inner);
    put(VisPart::gif, w.gif, w.inner);
    put(VisPart::gif_next, w.arrow, w.group);
    put(VisPart::look_1bit, w.look1, w.inner);
    put(VisPart::look_crt, w.look2, w.inner);
    put(VisPart::look_block, w.look3, w.group);
    put(VisPart::rate_half, w.rate, w.inner);
    put(VisPart::rate_one, w.rate, w.inner);
    put(VisPart::rate_two, w.rate, w.group);
    put(VisPart::intensity, 10 * w.segment + 9 * 2 + w.pct, w.group);
    put(VisPart::colour_track, w.col1, w.inner);
    put(VisPart::colour_mono, w.col2, w.inner);
    put(VisPart::colour_palette, w.col3, w.group);
    put(VisPart::calm, w.calm, w.inner);
    put(VisPart::on, w.on, w.group);
    // DONE at the right end, next to PANIC (which stays the bar's).
    l.parts[static_cast<std::size_t>(VisPart::done)] = Rect{std::max(x, right - w.group - w.done), 2, w.done, 44};
    return l;
}

Rect intensity_segment(const VisStripLayout& layout, int n) noexcept
{
    const Rect& p = layout[VisPart::intensity];
    n = std::clamp(n, 1, intensity_steps);
    return {p.x + (n - 1) * (layout.segment + layout.segment_gap), p.y + 4, layout.segment, p.h - 8};
}

int intensity_at(const VisStripLayout& layout, int x) noexcept
{
    const Rect& p = layout[VisPart::intensity];
    const int pitch = layout.segment + layout.segment_gap;
    return std::clamp((x - p.x) / std::max(1, pitch) + 1, 1, intensity_steps);
}

Rect picker_rect(const Rect& gif_part, std::size_t rows, int window_h) noexcept
{
    const int y = gif_part.bottom() + 4;
    const int h = std::min(static_cast<int>(rows) * picker_row, std::max(picker_row, window_h - y - 8));
    return {gif_part.x, y, std::max(300, gif_part.w), h};
}

// ---------------------------------------------------------------------------
// Actions

std::optional<VisAction> parse_action(std::string_view name)
{
    using K = VisAction::Kind;
    if (name.substr(0, 4) != "vis_") {
        return std::nullopt;
    }
    const auto rest = name.substr(4);
    if (rest == "on") return VisAction{K::on};
    if (rest == "gif_prev") return VisAction{K::gif_prev};
    if (rest == "gif_next") return VisAction{K::gif_next};
    if (rest == "look") return VisAction{K::look};
    if (rest == "rate") return VisAction{K::rate};
    if (rest == "colour") return VisAction{K::colour};
    if (rest == "calm") return VisAction{K::calm};
    if (rest == "intensity") return VisAction{K::intensity};
    if (rest == "strip") return VisAction{K::strip};
    if (rest.substr(0, 4) == "gif_") {
        const auto n = rest.substr(4);
        int v = 0;
        for (const char c : n) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            v = v * 10 + (c - '0');
        }
        if (!n.empty() && v >= 1 && v <= default_slots) {
            return VisAction{K::gif_slot, v - 1};
        }
        return std::nullopt;
    }
    if (rest.substr(0, 5) == "look_") {
        if (const auto l = parse_look(rest.substr(5))) {
            return VisAction{K::look_set, static_cast<int>(*l)};
        }
    }
    if (rest.substr(0, 5) == "rate_") {
        if (const auto r = parse_rate(rest.substr(5))) {
            return VisAction{K::rate_set, static_cast<int>(*r)};
        }
    }
    if (rest.substr(0, 7) == "colour_") {
        if (const auto c = parse_colour(rest.substr(7))) {
            return VisAction{K::colour_set, static_cast<int>(*c)};
        }
    }
    return std::nullopt;
}

std::string action_name(const VisAction& a)
{
    using K = VisAction::Kind;
    switch (a.kind) {
    case K::on: return "vis_on";
    case K::gif_prev: return "vis_gif_prev";
    case K::gif_next: return "vis_gif_next";
    case K::gif_slot: return "vis_gif_" + std::to_string(a.arg + 1);
    case K::look: return "vis_look";
    case K::look_set: return "vis_look_" + std::string(look_key(static_cast<Look>(a.arg)));
    case K::rate: return "vis_rate";
    case K::rate_set: return "vis_rate_" + std::string(rate_key(static_cast<Rate>(a.arg)));
    case K::colour: return "vis_colour";
    case K::colour_set: return "vis_colour_" + std::string(colour_key(static_cast<ColourSource>(a.arg)));
    case K::calm: return "vis_calm";
    case K::intensity: return "vis_intensity";
    case K::strip: return "vis_strip";
    }
    return {};
}

bool is_value_action(std::string_view name)
{
    return name == "vis_intensity";
}

std::optional<VisAction> part_action(VisPart part)
{
    using K = VisAction::Kind;
    switch (part) {
    case VisPart::gif_prev: return VisAction{K::gif_prev};
    case VisPart::gif_next: return VisAction{K::gif_next};
    case VisPart::look_1bit: return VisAction{K::look_set, static_cast<int>(Look::one_bit)};
    case VisPart::look_crt: return VisAction{K::look_set, static_cast<int>(Look::crt)};
    case VisPart::look_block: return VisAction{K::look_set, static_cast<int>(Look::block)};
    case VisPart::rate_half: return VisAction{K::rate_set, static_cast<int>(Rate::half)};
    case VisPart::rate_one: return VisAction{K::rate_set, static_cast<int>(Rate::one)};
    case VisPart::rate_two: return VisAction{K::rate_set, static_cast<int>(Rate::two)};
    case VisPart::intensity: return VisAction{K::intensity};
    case VisPart::colour_track: return VisAction{K::colour_set, static_cast<int>(ColourSource::track)};
    case VisPart::colour_mono: return VisAction{K::colour_set, static_cast<int>(ColourSource::mono)};
    case VisPart::colour_palette: return VisAction{K::colour_set, static_cast<int>(ColourSource::palette)};
    case VisPart::calm: return VisAction{K::calm};
    case VisPart::on: return VisAction{K::on};
    default: return std::nullopt;
    }
}

// ---------------------------------------------------------------------------
// Control

void Control::add_loaded(const std::string& path)
{
    std::erase(loaded_, path);
    loaded_.push_back(path);
}

std::vector<GifChoice> Control::choices() const
{
    std::vector<GifChoice> out;
    for (int i = 0; i < default_slots; ++i) {
        if (available_[static_cast<std::size_t>(i)]) {
            out.push_back({i, {}});
        }
    }
    for (const auto& p : loaded_) {
        out.push_back({-1, p});
    }
    return out;
}

Settings& Control::target(bool playing)
{
    if (!playing) {
        if (pending_) {
            settings_ = *pending_; // stopped: what waited lands now
            pending_.reset();
        }
        return settings_;
    }
    if (!pending_) {
        pending_ = settings_;
    }
    return *pending_;
}

bool Control::apply(const VisAction& action, bool pressed, float value, double now_ms, bool playing)
{
    using K = VisAction::Kind;
    const auto both = [&](auto f) {
        f(settings_);
        if (pending_) {
            f(*pending_);
        }
    };
    if (!pressed) {
        // CALM held: momentary.
        if (action.kind == K::calm && calm_down_ms_ >= 0.0) {
            const bool held = now_ms - calm_down_ms_ >= calm_hold_ms;
            calm_down_ms_ = -1.0;
            if (held) {
                both([](Settings& s) { s.calm = !s.calm; });
                return true;
            }
        }
        return false;
    }
    switch (action.kind) {
    case K::on: both([](Settings& s) { s.on = !s.on; }); return true;
    case K::gif_prev:
    case K::gif_next: {
        const auto list = choices();
        if (list.empty()) {
            return false;
        }
        const Settings& cur = shown();
        const GifChoice now{cur.slot, cur.slot < 0 ? cur.path : std::string()};
        std::size_t i = 0;
        const auto it = std::find(list.begin(), list.end(), now);
        if (it != list.end()) {
            const auto at = static_cast<std::size_t>(it - list.begin());
            i = action.kind == K::gif_next ? (at + 1) % list.size() : (at + list.size() - 1) % list.size();
        }
        return pick(list[i], playing);
    }
    case K::gif_slot:
        if (action.arg < 0 || action.arg >= default_slots || !available_[static_cast<std::size_t>(action.arg)]) {
            return false;
        }
        return pick({action.arg, {}}, playing);
    case K::look: {
        auto& s = target(playing);
        s.look = static_cast<Look>((static_cast<int>(s.look) + 1) % 3);
        return true;
    }
    case K::look_set: target(playing).look = static_cast<Look>(std::clamp(action.arg, 0, 2)); return true;
    case K::rate: both([](Settings& s) { s.rate = static_cast<Rate>((static_cast<int>(s.rate) + 1) % 3); }); return true;
    case K::rate_set: both([&](Settings& s) { s.rate = static_cast<Rate>(std::clamp(action.arg, 0, 2)); }); return true;
    case K::colour:
        both([](Settings& s) { s.colour = static_cast<ColourSource>((static_cast<int>(s.colour) + 1) % 3); });
        return true;
    case K::colour_set:
        both([&](Settings& s) { s.colour = static_cast<ColourSource>(std::clamp(action.arg, 0, 2)); });
        return true;
    case K::calm:
        calm_down_ms_ = now_ms;
        both([](Settings& s) { s.calm = !s.calm; });
        return true;
    case K::intensity: {
        const int v = action.arg > 0 ? action.arg
                                     : static_cast<int>(std::lround(1.0f + std::clamp(value, 0.0f, 1.0f) * 9.0f));
        both([&](Settings& s) { s.intensity = std::clamp(v, 1, intensity_steps); });
        return true;
    }
    case K::strip: return false; // the app opens the strip
    }
    return false;
}

bool Control::pick(const GifChoice& choice, bool playing)
{
    auto& s = target(playing);
    if (s.slot == choice.slot && (choice.slot >= 0 || s.path == choice.path)) {
        if (playing && pending_ && *pending_ == settings_) {
            pending_.reset();
        }
        return false;
    }
    s.slot = choice.slot;
    s.path = choice.slot < 0 ? choice.path : std::string();
    return true;
}

bool Control::bar()
{
    if (!pending_) {
        return false;
    }
    settings_ = *pending_;
    pending_.reset();
    return true;
}

// ---------------------------------------------------------------------------
// Demo

std::optional<Demo> parse_demo(std::string_view name)
{
    Demo d;
    d.name = std::string(name);
    if (name == "playing" || name.empty()) {
        return d;
    }
    if (name == "sixteen") { // 16 tracks playing (ADR 0201's frame and GPU budgets)
        d.tracks = 16;
        return d;
    }
    if (name == "idle") {
        d.playing = false;
        d.keys = false;
        return d;
    }
    if (name == "in") {
        d.playing = false;
        return d;
    }
    if (name == "out") {
        d.keys = false;
        return d;
    }
    if (name == "calm") {
        d.calm = true;
        return d;
    }
    if (name == "crt") {
        d.look = Look::crt;
        return d;
    }
    if (name == "block") {
        d.look = Look::block;
        return d;
    }
    if (name == "mono") {
        d.colour = ColourSource::mono;
        return d;
    }
    if (name == "palette") {
        d.colour = ColourSource::palette;
        return d;
    }
    if (name == "strip") {
        d.strip = true;
        return d;
    }
    if (name == "picker") {
        d.strip = true;
        d.picker = true;
        return d;
    }
    if (name == "nogif") {
        d.no_gif = true;
        return d;
    }
    if (name == "slowed") {
        d.slowed = true;
        return d;
    }
    if (name == "frozen") {
        d.frozen = true;
        return d;
    }
    if (name == "toobig") {
        d.too_big = true;
        return d;
    }
    if (name == "off") {
        d.off = true;
        return d;
    }
    return std::nullopt;
}

void demo_state(ViewState& state, const Demo& demo, double now_ms)
{
    const auto tracks = static_cast<std::size_t>(std::clamp(demo.tracks, 1, layers_max));
    state.track_count = std::max(state.track_count, tracks);
    auto& t = state.transport;
    t.tempo_bpm = 120.0;
    t.grid_tempo_bpm = 120.0f;
    t.beats_per_bar = 4;
    const double beats = std::max(0.0, now_ms) / 500.0;
    t.playing = demo.playing;
    if (demo.playing) {
        t.song_beats = beats;
        const auto whole = static_cast<std::uint64_t>(beats);
        t.bar = static_cast<std::uint32_t>(whole / 4);
        t.beat = static_cast<std::uint32_t>(whole % 4);
    }
    const auto step = static_cast<std::uint64_t>(beats * 4.0);
    for (std::size_t i = 0; i < tracks; ++i) {
        auto& tv = state.tracks[i];
        tv.has_sound = true;
        tv.clip_pitches = {};
        if (!demo.playing) {
            tv.out_peak = {};
            continue;
        }
        // A level per 1/16, from a hash: -36..0 dB.
        const float h = hash289(static_cast<float>(step % 289), static_cast<float>(i * 37 + 11), 3.0f);
        const float beat_fall = 1.0f - static_cast<float>(std::fmod(beats, 1.0)) * (i == 0 ? 0.9f : 0.3f);
        const float db = -36.0f + 36.0f * h * beat_fall;
        const float peak = std::pow(10.0f, db / 20.0f);
        // Panned around the stereo field (0201: L left, R right): track 2
        // hard left, track 3 hard right, the rest in between.
        const float pan = i == 1 ? -1.0f : i == 2 ? 1.0f : static_cast<float>(i % 3) * 0.5f - 0.5f;
        tv.out_peak = {peak * std::min(1.0f, 1.0f - pan), peak * std::min(1.0f, 1.0f + pan)};
        // Kept in MIDI's 0..127 (issue #464: past track 13 it ran past the
        // 128-bit set and wrote beyond the array).
        const int pitch = (36 + static_cast<int>(i) * 7 + static_cast<int>(step % 4) * 2) % 128;
        tv.clip_pitches[static_cast<std::size_t>(pitch / 64)] |= std::uint64_t{1} << (pitch % 64);
        tv.clip_playing = true;
    }
    // A live input on track 4 (the left side).
    {
        auto& tv = state.tracks[3];
        const float db = -18.0f + 8.0f * static_cast<float>(std::sin(now_ms / 310.0));
        const float peak = std::pow(10.0f, db / 20.0f);
        tv.source_peak = {peak, peak};
    }
    state.playheads.count = 0;
    if (demo.playing) {
        for (std::size_t i = 0; i < 3; ++i) {
            auto& p = state.playheads.shown[i];
            p.track = static_cast<std::uint8_t>(i);
            p.note = static_cast<std::uint8_t>(48 + i * 5 + (step % 8));
            p.slot = static_cast<std::uint16_t>(i);
        }
        state.playheads.count = 3;
        // A clip note per 1/8 into the note log (the track words).
        const auto eighths = static_cast<std::uint64_t>(beats * 2.0);
        int pushed = 0;
        while (state.notes.count < eighths && pushed < 8) {
            const std::uint64_t n = state.notes.count;
            NoteHit hit;
            hit.track = static_cast<std::uint8_t>(n % 3);
            hit.pitch = static_cast<std::uint8_t>(36 + (n % 3) * 7 + (n % 5) * 2);
            hit.velocity = static_cast<std::uint8_t>(80 + (n * 13) % 40);
            state.notes.push(hit);
            ++pushed;
        }
    }
}

KeysView demo_keys(const Demo& demo, double now_ms)
{
    KeysView k;
    if (!demo.keys) {
        return k;
    }
    const auto beat = static_cast<int>(std::max(0.0, now_ms) / 500.0);
    const int base = 48 + (beat % 4) * 2;
    k.chips = {{static_cast<std::uint8_t>(base), true}, {static_cast<std::uint8_t>(base + 4), true},
               {static_cast<std::uint8_t>(base + 7), true}};
    k.velocity = 100;
    return k;
}

} // namespace pun::ui::visuals
