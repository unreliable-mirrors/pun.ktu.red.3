// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Shape.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/import_sound.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/sound_in.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace pun::app {

namespace {

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

// One line of text through the image cache (ADR 0110).
void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw(g, s, r, just, true, c);
}

// Widths are measured once per (string, size): measuring in paint is a cost
// of its own (0110).
int text_width(const juce::String& s, float size)
{
    static std::map<std::pair<juce::String, float>, int> widths;
    const auto key = std::make_pair(s, size);
    if (const auto it = widths.find(key); it != widths.end()) {
        return it->second;
    }
    if (widths.size() > 256) {
        widths.clear();
    }
    const int w = juce::roundToInt(text_cache::width(theme::font(size), s));
    widths.emplace(key, w);
    return w;
}

float display_scale(const juce::Component& c)
{
    if (const auto* d = juce::Desktop::getInstance().getDisplays().getDisplayForRect(c.getScreenBounds())) {
        return static_cast<float>(d->scale);
    }
    return 1.0f;
}

bool is_tab(ui::Handle h) noexcept
{
    return h == ui::Handle::start || h == ui::Handle::end || h == ui::Handle::loop_start || h == ui::Handle::loop_end;
}

} // namespace

ShapeComponent::ShapeComponent(ui::ViewModel& model)
    : model_(model), controls_(std::make_unique<ShapeControls>(model)), speech_(model), colour_(theme::track_colour(0))
{
    setOpaque(true);
    controls_->on_edit = [this](const engine::SamplerZone& zone, const ui::UndoTag& tag) { edit_zone(zone, tag); };
    controls_->on_load_into = [this](engine::SoundSlot into) {
        if (on_load_into) {
            on_load_into(into);
        }
    };
    controls_->on_sounds = [this] {
        if (on_sounds) {
            on_sounds();
        }
    };
    controls_->on_save_sound = [this] { // issue #194
        if (on_save_sound) {
            on_save_sound();
        }
    };
    controls_->post_message = [this](const juce::String& text, ui::MessageKind kind) {
        if (post_message) {
            post_message(text, kind);
        }
    };
    // Issue #152: the envelope switch flipped. An envelope handle held ends where it
    // is (it was the other envelope's); the display redraws.
    controls_->on_env_view = [this](ui::EnvView) {
        if (!is_tab(drag_.handle) && drag_.handle != ui::Handle::none && !demo_drag_) {
            cancel_drag();
        }
        repaint(strips_area());
    };
    addAndMakeVisible(*controls_);
    // Issue #201 (ADR 0233): EDIT KEYMAP, for a keymap sound, over the wave
    // strip's tab row (a keymap has no S / E tabs).
    edit_keymap_.set_colour(theme::green);
    edit_keymap_.on_tap = [this] {
        if (on_edit_keymap) {
            on_edit_keymap(controls_->sound_view().target == engine::SoundSlot::a ? engine::SoundSlot::a
                                                                              : engine::SoundSlot::b);
        }
    };
    addChildComponent(edit_keymap_);
    controls_->on_speech = [this](engine::SoundSlot slot) { make_speech(slot, true); }; // issue #353
    // Issue #444 (ADR 0466): the controls lay the block out (the lanes, the
    // strip, the zones: the edited sound and the page decide what shows).
    controls_->on_layout = [this] { adopt_layout(); };
    addAndMakeVisible(speech_);
}

void ShapeComponent::adopt_layout()
{
    // The page decides where EDIT KEYMAP, VOICE, LANGUAGE and UNDO go, even
    // when the lanes and the strip stay as they were.
    const auto& l = controls_->controls_layout().shape;
    const bool changed = !(l == layout_);
    layout_ = l;
    place_edit_keymap();
    place_speech();
    if (changed) {
        update_waves();
        repaint();
    }
}

void ShapeComponent::make_speech(engine::SoundSlot slot, bool type)
{
    if (!has_zone_ || (slot == engine::SoundSlot::b && !sounds_[0].present)) {
        return;
    }
    if (slot == engine::SoundSlot::b) {
        controls_->set_target(slot);
    }
    // Issue #456: the sound before comes back with the set's UNDO.
    edit_zone(ui::with_speech(zone_, slot), {ui::sound_undo_label("SPEECH", track_, slot), 0});
    // Issue #444: VOICE and LANGUAGE are SOURCE's; on its page where there are pages.
    controls_->show_page(ui::ShapePage::source);
    if (type) {
        speech_.type_next(slot);
    }
}

void ShapeComponent::place_speech()
{
    std::array<ui::Rect, 2> areas{};
    for (std::size_t i = 0; i < areas.size(); ++i) {
        const auto& s = layout_.strips[i];
        if (sounds_[i].is_speech() && layout_.shown(i)) {
            areas[i] = {s.top_tabs.x, s.top_tabs.y, s.top_tabs.w, s.bottom_tabs.bottom() - s.top_tabs.y};
        }
    }
    speech_.setBounds(getLocalBounds());
    const auto& cl = controls_->controls_layout();
    speech_.place(areas, {cl.speech_voice, cl.speech_language, controls_->sound_view().target});
}

ShapeComponent::~ShapeComponent() = default;

void ShapeComponent::paintOverChildren(juce::Graphics& g)
{
    if (learning() && edit_keymap_.isVisible()) {
        paint_learn_tag(g, edit_keymap_.getBounds(), std::string(ui::keymap_edit_action));
    }
}

void ShapeComponent::place_edit_keymap()
{
    // Issue #444 (ADR 0466): in SOURCE's first cells, for the edited keymap.
    const auto& r = controls_->controls_layout().edit_keymap;
    if (r.empty()) {
        edit_keymap_.setVisible(false);
        return;
    }
    edit_keymap_.setBounds(to_juce(r).withTrimmedTop(ui::shape_ctl::label_h));
    edit_keymap_.setInterceptsMouseClicks(!learning(), !learning());
    edit_keymap_.setVisible(true);
}

void ShapeComponent::set_track_label(const juce::String& number, const juce::String& name, juce::Colour colour)
{
    if (number != number_ || name != name_ || colour != colour_) {
        number_ = number;
        name_ = name;
        colour_ = colour;
        repaint(to_juce(layout_.header));
    }
}

void ShapeComponent::set_demo_drag(ui::Handle handle)
{
    demo_drag_ = handle != ui::Handle::none;
    drag_ = {handle, engine::SoundSlot::a};
    drag_snap_ = demo_drag_; // shown as a SHIFT drag: the snap box filled, the 1/16 grid
    repaint();
}

bool ShapeComponent::wave_ready(std::size_t strip) const noexcept
{
    return strip < waves_.size() && waves_[strip].image.isValid();
}

ui::Rect ShapeComponent::bounds_rect() const
{
    return {ui::shape::pad, 0, getWidth() - 2 * ui::shape::pad, getHeight()};
}

bool ShapeComponent::snapping() const
{
    if (drag_.handle != ui::Handle::none) {
        return drag_snap_;
    }
    return juce::ModifierKeys::currentModifiers.isShiftDown();
}

juce::Rectangle<int> ShapeComponent::strips_area() const
{
    // The lanes (or the strip) with their bands.
    juce::Rectangle<int> r;
    for (std::size_t i = 0; i < layout_.strips.size(); ++i) {
        const auto& s = layout_.strips[i];
        if (!layout_.shown(i)) {
            continue;
        }
        const auto lane = layout_.lanes[i].frame.empty() ? to_juce(s.top_tabs).getUnion(to_juce(s.bottom_tabs))
                                                         : to_juce(layout_.lanes[i].frame);
        r = r.isEmpty() ? lane : r.getUnion(lane);
    }
    return r.withX(0).withWidth(getWidth());
}

void ShapeComponent::resized()
{
    controls_->setBounds(getLocalBounds()); // issue #444: over the block; it lays it out (adopt_layout)
    adopt_layout();
    place_edit_keymap();
    place_speech();
    update_waves();
    repaint();
}

void ShapeComponent::set_zone(const engine::SamplerZone& zone, bool has_zone)
{
    zone_ = zone;
    has_zone_ = has_zone;
    sounds_[0] = ui::shape_sound(zone, engine::SoundSlot::a);
    sounds_[1] = ui::shape_sound(zone, engine::SoundSlot::b);
    // The views (issue #97): a sound new to its strip gets the view kept for
    // it on this track, else the fit (after a take or a load: what plays).
    for (std::size_t i = 0; i < sounds_.size(); ++i) {
        auto& s = sounds_[i];
        if (s.wave.get() != view_sound_[i]) {
            view_sound_[i] = s.wave.get();
            const auto* kept = track_ < ui::max_tracks ? &kept_views_[track_][i] : nullptr;
            if (kept != nullptr && s.wave != nullptr && kept->sound.lock() == s.wave) {
                views_[i] = kept->view;
            } else if (demo_) {
                views_[i] = ui::demo_shape_view(*demo_, s, 0.0);
            } else {
                views_[i] = ui::fit_view(s);
            }
        }
        views_[i] = ui::clamp_view(views_[i], s.frames);
        s.view = views_[i];
        if (track_ < ui::max_tracks && s.wave != nullptr) {
            kept_views_[track_][i] = {s.wave, views_[i]};
        }
    }
    // Issue #191: the WARP view on the sound the controls edit.
    const auto wt = controls_->sound_view().target;
    for (std::size_t i = 0; i < sounds_.size(); ++i) {
        sounds_[i].warp_edit =
            controls_->warp_edit() && sounds_[i].warpable && (i == 1) == (wt == engine::SoundSlot::b);
    }
    layout_ = controls_->controls_layout().shape; // issue #444: B came or went, the edited sound
    place_edit_keymap();
    place_speech();
    update_waves();
}

void ShapeComponent::sync_warp_view()
{
    const auto wt = controls_->sound_view().target;
    bool changed = false;
    for (std::size_t i = 0; i < sounds_.size(); ++i) {
        const bool on =
            controls_->warp_edit() && sounds_[i].warpable && (i == 1) == (wt == engine::SoundSlot::b);
        if (sounds_[i].warp_edit != on) {
            sounds_[i].warp_edit = on;
            changed = true;
        }
    }
    if (!changed) {
        return;
    }
    if (warp_drag_ && !sounds_[warp_drag_->slot == engine::SoundSlot::b ? 1 : 0].warp_edit) {
        end_warp_drag(); // the view closed mid-drag: it ends where it is
    }
    repaint(strips_area());
}

void ShapeComponent::flash_warp(engine::WarpRefusal why)
{
    warp_flash_ = str(ui::warp_refused_text(why));
    warp_flash_until_ = std::max(0.0, last_tick_ms_) + ui::warp_refusal_ms;
}

void ShapeComponent::update_waves()
{
    const float scale = display_scale(*this);
    for (std::size_t i = 0; i < waves_.size(); ++i) {
        auto& w = waves_[i];
        const auto& s = sounds_[i];
        if (!s.present || !layout_.shown(i)) {
            w = {};
            continue;
        }
        const auto& rect = layout_.strips[i].wave;
        const int columns = std::max(1, juce::roundToInt(static_cast<float>(rect.w) * scale));
        const int rows = std::max(1, juce::roundToInt(static_cast<float>(rect.h) * scale));
        if (s.is_speech()) {
            w = {}; // issue #353: its panel
            continue;
        }
        if (s.is_osc()) {
            // Issue #169: one cycle of the wave (NOISE: a band), drawn once
            // into an image per wave and size.
            if (w.osc == s.osc.wave && w.columns == columns && w.image.isValid() && w.image.getHeight() == rows) {
                continue;
            }
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            const bool band = s.osc.wave == engine::OscWave::noise;
            const auto cycle = ui::osc_cycle(s.osc.wave, band ? std::max(8, columns / 3) : std::min(columns, 512));
            juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
            {
                juce::Graphics g(image);
                const float mid = static_cast<float>(rows) * 0.5f;
                const float amp = std::max(1.0f, mid * 0.8f);
                const auto n = static_cast<float>(cycle.y.size() - 1);
                juce::Path path;
                for (std::size_t k = 0; k < cycle.y.size(); ++k) {
                    const float x = static_cast<float>(k) / n * static_cast<float>(columns - 1);
                    const float y = mid - cycle.y[k] * amp;
                    if (k == 0) {
                        path.startNewSubPath(x, y);
                    } else {
                        path.lineTo(x, y);
                    }
                }
                g.setColour(theme::dim(theme::green));
                g.fillRect(0.0f, mid, static_cast<float>(columns), 1.0f); // the zero line
                g.setColour(cycle.band ? theme::green.withAlpha(0.7f) : theme::green);
                g.strokePath(path, juce::PathStrokeType(std::max(1.5f, 2.0f * scale)));
            }
            last_wave_ms_ = juce::Time::getMillisecondCounterHiRes() - t0;
            w = {};
            w.osc = s.osc.wave;
            w.columns = columns;
            w.image = image;
            repaint(to_juce(layout_.strips[i].wave));
            continue;
        }
        if (s.is_keymap()) {
            // Issue #199 (ADR 0223): the key-span bar, drawn once into an
            // image per keymap and size: the keys of the span's octaves along
            // the bottom (C's marked), each zone's key range a bar above them,
            // zones that overlap (velocity layers) in lanes.
            if (w.keymap == s.keymap && w.columns == columns && w.image.isValid() && w.image.getHeight() == rows) {
                continue;
            }
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            const auto bars = ui::keymap_bars(*s.keymap);
            juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
            {
                juce::Graphics g(image);
                const int keys = std::max(1, bars.last_key - bars.first_key + 1);
                const float kw = static_cast<float>(columns) / static_cast<float>(keys);
                const auto kx = [&](int key) { return static_cast<float>(key - bars.first_key) * kw; };
                const float fh = static_cast<float>(rows);
                const float kb = std::clamp(fh * 0.22f, 10.0f * scale, 28.0f * scale); // the keys
                const float label_h = std::min(16.0f * scale, fh * 0.12f);
                const float top = 4.0f * scale;
                const float bottom = fh - kb - label_h - 3.0f * scale;
                // The keys: black ones filled, a line between white ones, C's strong.
                const float ky = fh - kb;
                g.setColour(theme::green.withAlpha(0.10f));
                g.fillRect(0.0f, ky, static_cast<float>(columns), kb);
                for (int k = bars.first_key; k <= bars.last_key; ++k) {
                    const int pc = k % 12;
                    const bool black = pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
                    if (black) {
                        g.setColour(theme::green.withAlpha(0.32f));
                        g.fillRect(kx(k), ky, kw, kb * 0.62f);
                    }
                    if (pc == 0) {
                        g.setColour(theme::green.withAlpha(0.8f));
                        g.fillRect(kx(k), ky - label_h, std::max(1.0f, scale), kb + label_h);
                        g.setFont(theme::font(12.0f * scale));
                        g.drawText(juce::String(ui::note_name(k)), juce::Rectangle<float>(kx(k) + 3.0f * scale, ky - label_h, 48.0f * scale, label_h),
                                   juce::Justification::centredLeft, false);
                    }
                }
                // The zones, a lane each where they overlap.
                const int lanes = std::max(1, bars.lanes);
                const float gap = std::max(1.0f, 2.0f * scale);
                const float lane_h = std::max(2.0f, (bottom - top - static_cast<float>(lanes - 1) * gap) /
                                                        static_cast<float>(lanes));
                for (const auto& z : bars.zones) {
                    const float x0 = kx(z.key_lo);
                    const float x1 = kx(z.key_hi + 1);
                    const float y = top + static_cast<float>(z.lane) * (lane_h + gap);
                    g.setColour(theme::green.withAlpha(0.85f));
                    g.fillRect(juce::Rectangle<float>(x0, y, std::max(1.0f, x1 - x0 - gap), lane_h));
                }
            }
            last_wave_ms_ = juce::Time::getMillisecondCounterHiRes() - t0;
            w = {};
            w.keymap = s.keymap;
            w.first_key = bars.first_key;
            w.last_key = bars.last_key;
            w.columns = columns;
            w.image = image;
            repaint(to_juce(layout_.strips[i].wave));
            continue;
        }
        const auto view = ui::view_of(s);
        if (w.sound == s.wave.get() && w.channels == s.channels && w.columns == columns && w.image.isValid() &&
            w.image.getHeight() == rows && w.view == view) {
            continue;
        }
        // The pyramid (built once per sound on WavePeaks' thread); the
        // visible range's column peaks come from its level that fits, here:
        // about two Peaks a column, never the samples (issue #97). Issue
        // #295: of the channels the voices read (CHANNELS L, R or MONO).
        const auto overview = peaks_.overview(s.wave, s.channels);
        if (overview == nullptr) {
            if (w.sound != s.wave.get()) {
                w = {}; // another sound: nothing until its pyramid comes (a resize keeps the old image)
            }
            continue;
        }
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        const auto peaks = ui::column_peaks(*overview, view.from, view.to, columns);
        // Drawn once into an image (never from samples in paint): one column
        // a pixel, the min / max as a bar around the middle, the ends
        // antialiased by their cover.
        juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
        {
            const juce::Image::BitmapData px(image, juce::Image::BitmapData::writeOnly);
            const juce::PixelARGB ink = theme::green.getPixelARGB(); // premultiplied
            const float mid = static_cast<float>(rows) * 0.5f;
            const float amp = std::max(1.0f, mid - 1.0f);
            for (int x = 0; x < columns && x < static_cast<int>(peaks.size()); ++x) {
                const auto& p = peaks[static_cast<std::size_t>(x)];
                float y0 = mid - std::clamp(p.hi, -1.0f, 1.0f) * amp;
                float y1 = mid - std::clamp(p.lo, -1.0f, 1.0f) * amp;
                if (y1 - y0 < 1.0f) {
                    const float c = (y0 + y1) * 0.5f;
                    y0 = c - 0.5f;
                    y1 = c + 0.5f;
                }
                y0 = std::max(0.0f, y0);
                y1 = std::min(static_cast<float>(rows), y1);
                const int r0 = static_cast<int>(std::floor(y0));
                const int r1 = std::min(rows - 1, static_cast<int>(std::ceil(y1)) - 1);
                for (int y = r0; y <= r1; ++y) {
                    const float cover =
                        std::min(y1, static_cast<float>(y + 1)) - std::max(y0, static_cast<float>(y));
                    auto pixel = ink;
                    if (cover < 0.999f) {
                        pixel.multiplyAlpha(std::clamp(static_cast<int>(cover * 255.0f + 0.5f), 0, 255));
                    }
                    *reinterpret_cast<juce::PixelARGB*>(px.getPixelPointer(x, y)) = pixel;
                }
            }
        }
        last_wave_ms_ = juce::Time::getMillisecondCounterHiRes() - t0;
        w.peaks = nullptr;
        w.sound = s.wave.get();
        w.channels = s.channels;
        w.columns = columns;
        w.view = view;
        w.image = image;
        repaint(to_juce(layout_.strips[i].wave));
    }
}

void ShapeComponent::tick(std::uint32_t dirty, double now_ms)
{
    const auto& shape = model_.shape();
    const auto& state = model_.state();
    // Another track selected, or SHAPE not on screen, mid-drag: the drag
    // ends where it is and its audition stops (issue #106).
    if (any_drag() && !demo_drag_ && (shape.track != track_ || !isShowing())) {
        cancel_drag();
    }
    const bool dragging = any_drag() && !demo_drag_;
    // The zone: from the engine unless a drag is moving it here.
    if (!dragging && (shape.serial != serial_ || shape.track != track_)) {
        serial_ = shape.serial;
        track_ = shape.track;
        set_zone(shape.zone, shape.has_zone);
        repaint();
    } else if ((!waves_[0].image.isValid() && !sounds_[0].is_speech()) || (sounds_[1].present && !waves_[1].image.isValid() && !sounds_[1].is_speech()) ||
               stale_channels(0) || stale_channels(1)) {
        update_waves(); // the peaks may have come (issue #295: of the channels now played)
    }
    const double dt_s = last_tick_ms_ >= 0.0 ? std::clamp((now_ms - last_tick_ms_) / 1000.0, 0.0, 0.1) : 0.0;
    last_tick_ms_ = now_ms;
    // Debug (--demo-shape=...-zooming): in and out about E, every tick.
    if (demo_ && demo_->view == ui::ShapeDemo::View::zooming) {
        if (demo_t0_ < 0.0) {
            demo_t0_ = now_ms;
        }
        for (std::size_t i = 0; i < layout_.strips.size(); ++i) {
            if (sounds_[i].present) {
                set_view(i, ui::demo_shape_view(*demo_, sounds_[i], now_ms - demo_t0_));
            }
        }
    }
    // Debug (--demo-shape=stretch, issue #189): A flips between 4 and 3.5
    // bars every 300 ms, so its stretched copy is always rendering.
    if (demo_ && demo_->stretch && has_zone_ && !dragging && zone_.source != nullptr &&
        (demo_stretch_ms_ < 0.0 || now_ms - demo_stretch_ms_ >= 300.0)) {
        demo_stretch_ms_ = now_ms;
        auto z = zone_;
        z.shape.bars = z.shape.bars == 4.0 ? 3.5 : 4.0;
        edit_zone(z, {ui::track_undo_label("SOUND", track_), 0}); // debug: --demo-shape=stretch
    }
    // A handle dragged to the wave's edge scrolls the view (issue #97), also
    // while the pointer rests there; the handle follows.
    if (dragging && drag_moved_ && dt_s > 0.0) {
        const auto i = view_strip(drag_.slot);
        const double delta = ui::edge_scroll_frames(views_[i], layout_.strips[i].wave, last_x_, dt_s);
        if (delta != 0.0) {
            const auto before = views_[i];
            set_view(i, ui::scroll_view(views_[i], sounds_[i].frames, delta));
            if (!(views_[i] == before)) {
                drag_at(last_x_, last_y_, drag_snap_);
            }
        }
    }
    // SHIFT pressed or let go while a wave handle is held still: the handle
    // snaps or comes free at once (ADR 0126).
    if (dragging && drag_moved_ && is_tab(drag_.handle) &&
        juce::ModifierKeys::currentModifiers.isShiftDown() != drag_snap_) {
        drag_at(last_x_, last_y_, juce::ModifierKeys::currentModifiers.isShiftDown());
    }
    // A drag's zone goes to the engine once per frame (it shapes the newest).
    publish_pending();
    // The trim audition (issue #106): started, moved or stopped once per
    // frame, as the zone is published; a full queue tries again next frame.
    (void)model_.sync_audition();
    hearing_ = str(ui::hearing_text(model_.trim_audition().held(), model_.audition_playing(),
                                    model_.audition_on_cue()));
    // Playheads (100 rounds a second while voices sound).
    if ((dirty & ui::dirty_playheads) != 0 || (dirty & ui::dirty_selection) != 0 || demo_drag_ ||
        state.playheads.count > 0 || !heads_[0].empty() || !heads_[1].empty()) {
        bool changed = false;
        for (std::size_t i = 0; i < heads_.size(); ++i) {
            auto heads = ui::playheads_of(state.playheads, state.selected,
                                          i == 0 ? engine::SoundSlot::a : engine::SoundSlot::b);
            if (heads != heads_[i]) {
                heads_[i] = std::move(heads);
                changed = true;
            }
        }
        if (changed) {
            repaint(strips_area());
        }
    }
    // The controls under the wave (issue #83): the zone as shown here, the
    // tape left of the notes sounding.
    controls_->update(zone_, has_zone_, track_ < ui::max_tracks ? track_ : state.selected, heads_[0]);
    // Issue #353: SPEECH's panels; what they and RATE published shows at once.
    if (track_ < ui::max_tracks) {
        speech_.tick(zone_, has_zone_, track_, heads_, dragging, now_ms);
    }
    if (!any_drag() && !pending_ && shape.track == track_ && shape.serial != serial_) {
        serial_ = shape.serial;
        set_zone(shape.zone, shape.has_zone);
        repaint();
    }
    // Issue #191: the WARP view (opened or closed by its tap, or by TIME or
    // KEEP PITCH); SHIFT pressed or let go while a warp marker is held.
    sync_warp_view();
    if (warp_drag_ && warp_drag_->moved && juce::ModifierKeys::currentModifiers.isShiftDown() != warp_drag_->free) {
        warp_drag_at(last_x_, last_y_, juce::ModifierKeys::currentModifiers.isShiftDown());
    }
    // The header (the root of the sound the controls edit, the snap) and the
    // readout, on a change.
    const auto target = controls_->target();
    const auto& key = shape.keys[target == engine::SoundSlot::b ? 1 : 0];
    const auto snap_sound = drag_.slot == engine::SoundSlot::b && sounds_[1].present ? sounds_[1] : sounds_[0];
    juce::String header;
    header << number_ << name_ << colour_.toString() << str(ui::shape_root_text(zone_, shape.keys, target))
           << (key.analyzing ? "1" : "0") << str(ui::snap_text(snap_sound.snap, snapping()))
           << (drag_.handle != ui::Handle::none ? "1" : "0") << hearing_;
    if (header != header_key_) {
        header_key_ = header;
        repaint(to_juce(layout_.header));
    }
    // Issue #185: a slice marker held reads its slice, key and place.
    // Issue #191: a warp marker held reads its beat (or why it is refused);
    // after a refused edit the reason, briefly; in the WARP view its count
    // and that the loop and slices are locked.
    // Issue #444 (ADR 0466): each lane's band reads its own sound; what is
    // dragged, refused or in the WARP view reads on its sound's lane (the
    // pages' strip: the edited sound's, over its L tabs).
    const std::size_t warp_strip = sounds_[1].warp_edit ? 1 : 0;
    juce::String active;
    std::size_t active_slot = 0;
    if (warp_drag_) {
        const bool is_b = warp_drag_->slot == engine::SoundSlot::b;
        active = str(ui::warp_drag_text(sounds_[is_b ? 1 : 0], warp_drag_->index, warp_drag_->beat,
                                        warp_drag_->refused, warp_drag_->off, is_b));
        active_slot = is_b ? 1 : 0;
    } else if (slice_drag_) {
        active_slot = slice_drag_->slot == engine::SoundSlot::b ? 1 : 0;
        active = str(ui::slice_drag_text(sounds_[active_slot], slice_drag_->at, slice_drag_->frame, slice_drag_->off,
                                         slice_drag_->slot == engine::SoundSlot::b));
    } else if (warp_flash_.isNotEmpty() && now_ms < warp_flash_until_) {
        active = warp_flash_;
        active_slot = target == engine::SoundSlot::b ? 1 : 0;
    } else if (sounds_[warp_strip].warp_edit && drag_.handle == ui::Handle::none) {
        active = str(ui::warp_idle_text(sounds_[warp_strip], warp_strip == 1));
        active_slot = warp_strip;
    } else if (drag_.handle != ui::Handle::none) {
        active = str(ui::shape_readout(zone_, sounds_, drag_, snapping(), env()));
        active_slot = drag_.slot == engine::SoundSlot::b && sounds_[1].present ? 1 : 0;
    }
    for (std::size_t i = 0; i < lane_info_.size(); ++i) {
        const auto slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        const juce::String info = active.isNotEmpty() && active_slot == i
                                      ? active
                                      : str(ui::shape_lane_readout(zone_, sounds_[i], slot));
        const juce::String name = str(ui::shape_lane_name(zone_, slot));
        if (info != lane_info_[i] || name != lane_name_[i]) {
            lane_info_[i] = info;
            lane_name_[i] = name;
            repaint(to_juce(layout_.lanes[i].band));
        }
    }
    const juce::String readout = layout_.readout.empty() ? juce::String() : lane_info_[target == engine::SoundSlot::b ? 1 : 0]; // issue #447: B's with no B too
    if (readout != readout_key_) {
        readout_key_ = readout;
        repaint(to_juce(layout_.readout));
    }
    // The edited lane's frame and name follow the Sound toggle and a lane tap.
    if (target != painted_target_) {
        painted_target_ = target;
        repaint(strips_area());
    }
    // MIDI learn: the handles' tags.
    juce::String learn = learning() ? juce::String(learn_->marked()) + "|" + juce::String(mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : 0) : juce::String();
    if (learn != learn_key_) {
        learn_key_ = learn;
        place_edit_keymap(); // while learning, a tap on EDIT KEYMAP picks it
        repaint(strips_area());
    }
}

void ShapeComponent::edit_zone(const engine::SamplerZone& zone, const ui::UndoTag& tag)
{
    set_zone(zone, has_zone_);
    pending_ = zone; // published at the next tick (once per frame)
    pending_tag_ = tag;
    repaint();
}

void ShapeComponent::publish_pending()
{
    if (!pending_) {
        return;
    }
    // Issue #455 (ADR 0477): a step of the track's instrument, named by the
    // edit; a drag's or a knob's frames fold into one (its merge key).
    {
        ui::SetHistory::Transaction step(model_.history(), pending_tag_.label, ui::UndoScope::of_track(track_),
                                         pending_tag_.merge);
        (void)model_.publish_zone(track_, *pending_);
    }
    serial_ = model_.shape().serial;
    pending_.reset();
}

void ShapeComponent::set_learn(ui::LearnSession* learn) noexcept
{
    speech_.set_learn(learn);
    learn_ = learn;
    controls_->set_learn(learn);
}

void ShapeComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    controls_->set_mapping(mapping);
    speech_.set_mapping(mapping);
    learn_key_ = "?";
}

void ShapeComponent::perform(const engine::AppAction& action)
{
    const auto a = ui::parse_shape_action(action.name);
    if (!a || !has_zone_) {
        return;
    }
    if (a->speech != ui::ShapeAction::Speech::none) {
        // Issue #353: presses, on the sound the controls edit.
        if (action.pressed && !action.continuous) {
            const auto slot = controls_->target();
            switch (a->speech) {
            case ui::ShapeAction::Speech::into: make_speech(a->slot, false); break;
            case ui::ShapeAction::Speech::voice: speech_.next_voice(slot); break;
            case ui::ShapeAction::Speech::language: speech_.toggle_languages(slot); break;
            case ui::ShapeAction::Speech::none: break;
            }
        }
        return;
    }
    if (a->view != ui::ShapeAction::View::none) {
        // Zoom and scroll (issue #97): the sound the controls edit.
        if (action.continuous) {
            const auto i = view_strip(controls_->target());
            const auto frames = sounds_[i].frames;
            set_view(i, a->view == ui::ShapeAction::View::zoom
                            ? ui::zoom_to_amount(views_[i], frames, static_cast<double>(action.value))
                            : ui::scroll_to_amount(views_[i], frames, static_cast<double>(action.value)));
        }
        return;
    }
    if (a->handle != ui::Handle::none) {
        // A wave handle follows a CC across the whole sound, free (ADR 0126).
        if (action.continuous) {
            edit_zone(ui::set_shape_handle(zone_, a->handle, a->slot, action.value),
                      ui::shape_handle_undo_tag(a->handle, track_, a->slot));
        }
        return;
    }
    controls_->perform(*a, action);
}

std::optional<float> ShapeComponent::knob_normal(std::string_view action) const
{
    const auto a = ui::parse_shape_action(action);
    if (!a || !has_zone_ || !ui::is_shape_value_action(action)) {
        return std::nullopt;
    }
    if (a->handle != ui::Handle::none) {
        return ui::shape_handle_normal(zone_, a->handle, a->slot);
    }
    if (a->ctl) {
        return controls_->knob_normal(*a->ctl);
    }
    return std::nullopt; // the zoom and the scroll: not touched
}

std::optional<int> ShapeComponent::choice_index(std::string_view action) const
{
    const auto a = ui::parse_shape_action(action);
    if (!a || !a->ctl || !has_zone_) {
        return std::nullopt;
    }
    return controls_->choice_index(*a->ctl);
}

void ShapeComponent::set_choice(std::string_view action, int option)
{
    const auto a = ui::parse_shape_action(action);
    if (a && a->ctl && has_zone_) {
        controls_->set_choice(*a->ctl, option);
    }
}

std::optional<juce::Rectangle<int>> ShapeComponent::knob_rect(std::string_view action) const
{
    const auto a = ui::parse_shape_action(action);
    if (!a || !has_zone_ || a->handle == ui::Handle::none) {
        return std::nullopt;
    }
    const auto i = a->slot == engine::SoundSlot::b ? 1u : 0u;
    const auto& s = sounds_[i];
    if (!s.has_wave() || i >= layout_.strips.size()) {
        return std::nullopt;
    }
    double frame = 0.0;
    bool top = true;
    switch (a->handle) {
    case ui::Handle::start: frame = static_cast<double>(s.start); break;
    case ui::Handle::end: frame = static_cast<double>(s.end); break;
    case ui::Handle::loop_start:
    case ui::Handle::loop_end:
        if (!s.loop_on) {
            return std::nullopt;
        }
        frame = static_cast<double>(a->handle == ui::Handle::loop_start ? s.loop_start : s.loop_end);
        top = false;
        break;
    default: return std::nullopt; // the envelope's: its knobs carry the tag
    }
    const auto r = to_juce(ui::tab_rect(layout_.strips[i], ui::view_of(s), frame, top, bounds_rect()));
    return r.isEmpty() ? std::nullopt : std::optional<juce::Rectangle<int>>(r);
}

std::vector<ui::KnobPanel> ShapeComponent::knob_panels() const
{
    // Issue #237: the controls' groups, moved into this component.
    if (!has_zone_) {
        return {};
    }
    auto panels = controls_->knob_panels();
    const int dx = controls_->getX(); // 0: the controls cover the block (issue #444)
    const int dy = controls_->getY();
    const auto move = [&](ui::Rect& r) {
        if (!r.empty()) {
            r.x += dx;
            r.y += dy;
        }
    };
    for (auto& p : panels) {
        for (auto& a : p.areas) {
            move(a);
        }
        for (auto& r : p.control_rects) {
            move(r);
        }
    }
    // Each wave: its handles.
    for (const auto slot : {engine::SoundSlot::a, engine::SoundSlot::b}) {
        const auto i = slot == engine::SoundSlot::b ? 1u : 0u;
        ui::KnobPanel p;
        p.controls = ui::shape_wave_knob_controls(sounds_[i], slot);
        if (p.controls.empty()) {
            continue;
        }
        p.id = ui::shape_wave_panel_id(slot);
        p.follows_track = true;
        if (layout_.shown(i)) {
            const auto& s = layout_.strips[i];
            ui::Rect u = s.top_tabs;
            for (const auto& r : {s.overview, s.wave, s.bottom_tabs}) {
                if (r.empty()) {
                    continue;
                }
                const int x = std::min(u.x, r.x);
                const int y = std::min(u.y, r.y);
                const int right = std::max(u.right(), r.right());
                const int bottom = std::max(u.bottom(), r.bottom());
                u = {x, y, right - x, bottom - y};
            }
            p.areas.push_back(u);
            for (const auto& action : p.controls) {
                const auto r = knob_rect(action);
                p.control_rects.push_back(r ? ui::Rect{r->getX(), r->getY(), r->getWidth(), r->getHeight()}
                                            : ui::Rect{});
            }
        }
        panels.push_back(std::move(p));
    }
    return panels;
}

// ---------------------------------------------------------------------------
// Dragging

void ShapeComponent::pointer_down(const juce::MouseEvent& e)
{
    ++gesture_; // issue #455: a press starts a gesture: its drag is one step of the set's UNDO
    if (demo_drag_) {
        demo_drag_ = false;
        drag_ = {};
    }
    // Issue #444 (ADR 0466): a tap on a lane edits its sound (B's with a B).
    if (!learning() && layout_.mode == ui::ShapeMode::lanes) {
        for (std::size_t i = 0; i < layout_.lanes.size(); ++i) {
            if (to_juce(layout_.lanes[i].frame).contains(e.getPosition()) && (i == 0 || sounds_[1].present)) {
                controls_->set_target(i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a);
            }
        }
    }
    const auto hit = ui::hit_handle(layout_, sounds_, zone_, env(), e.x, e.y, bounds_rect());
    if (hit.handle == ui::Handle::none && !learning()) {
        // Issue #191: a warp marker (its beat tab under the wave, or its line
        // on the wave) of the sound in the WARP view.
        for (std::size_t i = 0; i < sounds_.size(); ++i) {
            const int k = ui::hit_warp_marker(layout_.strips[i], sounds_[i], e.x, e.y, bounds_rect());
            if (k >= 0) {
                WarpDrag d;
                d.slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
                d.index = static_cast<std::size_t>(k);
                d.base = sounds_[i].warp;
                d.grab_frame = ui::x_frame(layout_.strips[i].wave, views_[i], static_cast<double>(e.x));
                const auto source = static_cast<double>(d.base[d.index].source);
                d.tab_frame = source;
                d.beat = d.base[d.index].beat;
                d.free = e.mods.isShiftDown();
                grab_dx_ = static_cast<double>(e.x) - ui::frame_x(layout_.strips[i].wave, views_[i], source);
                grab_dy_ = 0.0;
                last_x_ = e.x;
                last_y_ = e.y;
                warp_drag_ = std::move(d);
                warp_flash_until_ = -1.0;
                model_.trim_audition().release();
                repaint();
                return;
            }
        }
        // Issue #185: a slice marker (its key tab under the wave, or its line
        // on the wave) of a sound in SLICES.
        for (std::size_t i = 0; i < sounds_.size(); ++i) {
            const int k = ui::hit_slice_marker(layout_.strips[i], sounds_[i], e.x, e.y, bounds_rect());
            if (k > 0) {
                SliceDrag d;
                d.slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
                d.index = static_cast<std::size_t>(k);
                d.at = d.index;
                d.base = sounds_[i].markers;
                d.frame = static_cast<double>(d.base[d.index]);
                grab_dx_ = static_cast<double>(e.x) - ui::frame_x(layout_.strips[i].wave, views_[i], d.frame);
                grab_dy_ = 0.0;
                slice_drag_ = std::move(d);
                model_.trim_audition().release();
                repaint();
                return;
            }
        }
    }
    if (hit.handle == ui::Handle::none) {
        // The overview strip (issue #97): the view jumps to the press and
        // follows the drag. In MIDI learn: the overview picks the scroll, the
        // empty wave the zoom.
        const int o = ui::hit_overview(layout_, e.x, e.y);
        if (learning()) {
            if (edit_keymap_.isVisible() && edit_keymap_.getBounds().contains(e.getPosition())) {
                learn_->select(std::string(ui::keymap_edit_action)); // issue #201
                learn_key_ = "?";
                return;
            }
            if (o >= 0 || ui::hit_wave(layout_, e.x, e.y) >= 0) {
                learn_->select(std::string(o >= 0 ? ui::shape_scroll_action : ui::shape_zoom_action));
                learn_key_ = "?";
            }
            return;
        }
        if (o >= 0 && sounds_[static_cast<std::size_t>(o)].has_wave()) {
            overview_drag_ = o;
            const auto i = static_cast<std::size_t>(o);
            set_view(i, ui::view_around(sounds_[i].frames,
                                        ui::overview_frame(layout_.strips[i].overview, sounds_[i].frames, e.x),
                                        views_[i].span()));
        }
        return;
    }
    if (learning()) {
        // MIDI learn (issue #83): a tap picks the handle; a CC then moves it.
        learn_->select(ui::shape_handle_action_name(hit.handle, hit.slot, env()));
        learn_key_ = "?";
        return;
    }
    drag_ = hit;
    if (on_knob_touch) {
        on_knob_touch(ui::shape_handle_action_name(hit.handle, hit.slot, env())); // issue #131, #152
    }
    drag_snap_ = e.mods.isShiftDown();
    drag_moved_ = false;
    last_x_ = e.x;
    last_y_ = e.y;
    const auto i = hit.slot == engine::SoundSlot::b ? 1u : 0u;
    const auto& s = sounds_[i];
    // Issue #185: S or E moved in SLICES re-tidies the markers from these.
    tab_slice_base_.clear();
    if (s.slicing && (hit.handle == ui::Handle::start || hit.handle == ui::Handle::end)) {
        tab_slice_base_ = s.markers;
    }
    // A wave marker held: its region loops (issue #106, ADR 0130, 0133),
    // pushed at the next tick; the envelope's handles do not audition.
    if (const auto region = ui::audition_region(s, hit.handle); region && track_ < ui::max_tracks) {
        model_.trim_audition().grab(track_, hit.slot, *region);
    } else {
        model_.trim_audition().release();
    }
    const auto& strip = layout_.strips[i];
    double hx = 0.0;
    double hy = static_cast<double>(e.y);
    switch (hit.handle) {
    case ui::Handle::start: hx = static_cast<double>(s.start); break;
    case ui::Handle::end: hx = static_cast<double>(s.end); break;
    case ui::Handle::loop_start: hx = static_cast<double>(s.loop_start); break;
    case ui::Handle::loop_end: hx = static_cast<double>(s.loop_end); break;
    default: {
        const auto g = ui::view_env_geometry(zone_, env(), sounds_[0], 2);
        const auto& p = hit.handle == ui::Handle::attack    ? g.a
                        : hit.handle == ui::Handle::release ? g.r
                                                            : g.d; // D, or the pitch envelope's one
        // From the point itself (not the handle, which may be kept inside
        // the block), so the value moves from where it is.
        hx = p[0];
        hy = ui::level_y(strip.wave, p[1]);
        break;
    }
    }
    // A handle outside the view, pinned to the edge (issue #97): the view
    // moves so the handle is under the pointer; its value stays.
    if (!ui::in_view(views_[i], hx)) {
        set_view(i, ui::reveal_at(views_[i], s.frames, strip.wave, hx, static_cast<double>(e.x)));
    }
    grab_dx_ = static_cast<double>(e.x) - ui::frame_x(strip.wave, views_[i], hx);
    grab_dy_ = static_cast<double>(e.y) - hy;
    repaint();
}

void ShapeComponent::drag_to(const juce::MouseEvent& e)
{
    if (drag_.handle == ui::Handle::none) {
        return;
    }
    drag_moved_ = true;
    last_x_ = e.x;
    last_y_ = e.y;
    drag_at(e.x, e.y, e.mods.isShiftDown());
}

void ShapeComponent::drag_at(double x, double y, bool snap)
{
    const auto i = drag_.slot == engine::SoundSlot::b ? 1u : 0u;
    const auto& strip = layout_.strips[i];
    drag_snap_ = snap;
    const double frame = ui::x_frame(strip.wave, views_[i], x - grab_dx_);
    const double level = ui::y_level(layout_.strips[0].wave, y - grab_dy_);
    auto zone = ui::drag_handle(zone_, drag_.slot, drag_.handle, frame, level, drag_snap_, env());
    if (!tab_slice_base_.empty() && (drag_.handle == ui::Handle::start || drag_.handle == ui::Handle::end)) {
        // Issue #185: the markers tidied to the new S..E (the first the new S).
        zone = ui::with_markers(zone, drag_.slot,
                                ui::retidy_markers(ui::shape_sound(zone, drag_.slot), tab_slice_base_));
    }
    set_zone(zone, has_zone_);
    pending_ = std::move(zone);
    pending_tag_ = ui::shape_handle_undo_tag(drag_.handle, track_, drag_.slot);
    pending_tag_.merge = ui::merge_key("shape.drag", pending_tag_.merge, gesture_); // this drag alone
    // The audition's region follows (pushed once per frame, at the tick).
    if (model_.trim_audition().held()) {
        if (const auto region = ui::audition_region(sounds_[i], drag_.handle)) {
            model_.trim_audition().follow(region->start, region->end);
        }
    }
    repaint();
}

void ShapeComponent::slice_drag_at(double x, double y)
{
    if (!slice_drag_) {
        return;
    }
    auto& d = *slice_drag_;
    const auto si = d.slot == engine::SoundSlot::b ? 1u : 0u;
    const auto i = view_strip(d.slot);
    const auto& strip = layout_.strips[i];
    const ui::ShapeSound s = sounds_[si];
    d.moved = true;
    d.frame = std::clamp(ui::x_frame(strip.wave, views_[i], x - grab_dx_), static_cast<double>(s.start + 1),
                         static_cast<double>(std::max(s.start + 1, s.end - 1)));
    d.off = ui::slice_dragged_off(strip, y);
    // From the markers at the grab: one crossed mid-drag isn't lost.
    const auto markers = d.off ? ui::without_marker(s, d.base, d.index) : ui::moved_marker(s, d.base, d.index, d.frame);
    const auto at = static_cast<std::int64_t>(std::llround(d.frame));
    const auto found = std::find(markers.begin(), markers.end(), at);
    d.at = found != markers.end() ? static_cast<std::size_t>(found - markers.begin()) : d.index;
    auto zone = ui::with_markers(zone_, d.slot, markers);
    set_zone(zone, has_zone_);
    pending_ = std::move(zone);
    pending_tag_ = {ui::sound_undo_label("SLICE MARKER", track_, d.slot),
                    ui::merge_key("shape.slice_marker", track_, static_cast<std::uint64_t>(d.slot), gesture_)};
    repaint();
}

void ShapeComponent::end_slice_drag(bool)
{
    if (!slice_drag_) {
        return;
    }
    slice_drag_.reset();
    publish_pending(); // issue #455: the drag's step of the set's UNDO
    repaint();
}

void ShapeComponent::warp_drag_at(double x, double y, bool free)
{
    if (!warp_drag_) {
        return;
    }
    auto& d = *warp_drag_;
    const auto si = d.slot == engine::SoundSlot::b ? 1u : 0u;
    const auto i = view_strip(d.slot);
    const auto& strip = layout_.strips[i];
    const ui::ShapeSound s = sounds_[si];
    d.moved = true;
    d.free = free;
    last_x_ = x;
    last_y_ = y;
    const double frame = ui::x_frame(strip.wave, views_[i], x);
    d.tab_frame = ui::x_frame(strip.wave, views_[i], x - grab_dx_);
    d.off = ui::warp_dragged_off(strip, y);
    // From the markers at the grab; a refused beat leaves them as they were.
    ui::WarpList markers;
    if (d.off) {
        markers = ui::without_warp(d.base, d.index);
        d.refused = engine::WarpRefusal::none;
    } else {
        d.beat = ui::warp_drag_beat(s, d.base, d.index, d.grab_frame, frame, free);
        auto edit = ui::moved_warp(s, d.base, d.index, d.beat);
        d.refused = edit.refused;
        markers = std::move(edit.markers);
    }
    if (markers != s.warp) {
        auto zone = ui::with_warp_markers(zone_, d.slot, markers);
        set_zone(zone, has_zone_);
        pending_ = std::move(zone);
        pending_tag_ = {ui::sound_undo_label("WARP MARKER", track_, d.slot),
                        ui::merge_key("shape.warp_marker", track_, static_cast<std::uint64_t>(d.slot), gesture_)};
    }
    repaint();
}

void ShapeComponent::end_warp_drag()
{
    if (!warp_drag_) {
        return;
    }
    const WarpDrag d = std::move(*warp_drag_);
    warp_drag_.reset();
    publish_pending();
    // Let go on a refused beat: the marker stays as it was, the reason shows.
    if (d.moved && !d.off && d.refused != engine::WarpRefusal::none) {
        flash_warp(d.refused);
    }
    repaint();
}

void ShapeComponent::cancel_drag()
{
    model_.trim_audition().release();
    if (warp_drag_) {
        end_warp_drag(); // issue #191: ends where it is
        return;
    }
    if (slice_drag_) {
        end_slice_drag(true); // ends where it is
        return;
    }
    if (demo_drag_ || drag_.handle == ui::Handle::none) {
        return;
    }
    publish_pending();
    drag_ = {};
    drag_snap_ = false;
    drag_moved_ = false;
    repaint();
}

void ShapeComponent::visibilityChanged()
{
    if (!isVisible()) {
        cancel_drag(); // SHAPE hidden mid-drag: the audition stops
    }
}

void ShapeComponent::pointer_drag(const juce::MouseEvent& e)
{
    if (overview_drag_ >= 0) {
        const auto i = static_cast<std::size_t>(overview_drag_);
        set_view(i, ui::view_around(sounds_[i].frames,
                                    ui::overview_frame(layout_.strips[i].overview, sounds_[i].frames, e.x),
                                    views_[i].span()));
        return;
    }
    if (warp_drag_) {
        warp_drag_at(e.x, e.y, e.mods.isShiftDown()); // issue #191
        return;
    }
    if (slice_drag_) {
        slice_drag_at(e.x, e.y); // issue #185
        return;
    }
    drag_to(e);
}

void ShapeComponent::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (overview_drag_ >= 0) {
        overview_drag_ = -1;
        return;
    }
    if (warp_drag_) {
        // Issue #191: a warp marker let go where it is (off the wave: deleted).
        if (release != ui::PressGesture::Release::tap) {
            warp_drag_at(e.x, e.y, e.mods.isShiftDown());
        }
        end_warp_drag();
        return;
    }
    if (slice_drag_) {
        // Issue #185: a marker let go where it is (off the wave: deleted).
        if (release != ui::PressGesture::Release::tap) {
            slice_drag_at(e.x, e.y);
        }
        end_slice_drag(false);
        return;
    }
    if (drag_.handle == ui::Handle::none) {
        return;
    }
    if (release != ui::PressGesture::Release::tap) {
        drag_to(e);
    }
    publish_pending();
    model_.trim_audition().release(); // stopped at the next tick
    drag_ = {};
    drag_snap_ = false;
    drag_moved_ = false;
    repaint();
}

// ---------------------------------------------------------------------------
// Zoom (issue #97)

ui::WaveView ShapeComponent::view(std::size_t strip) const noexcept
{
    return strip < views_.size() ? views_[strip] : ui::WaveView{};
}

void ShapeComponent::set_view(std::size_t strip, const ui::WaveView& view)
{
    if (strip >= views_.size() || !sounds_[strip].has_wave()) {
        return;
    }
    const auto v = ui::clamp_view(view, sounds_[strip].frames);
    if (v == views_[strip]) {
        return;
    }
    views_[strip] = v;
    sounds_[strip].view = v;
    if (track_ < ui::max_tracks) {
        kept_views_[track_][strip] = {sounds_[strip].wave, v};
    }
    update_waves(); // the new range's image, from the pyramid (no wait)
    repaint(strips_area());
}

void ShapeComponent::set_demo_view(ui::ShapeDemo demo)
{
    demo_ = demo;
    demo_t0_ = -1.0;
    view_sound_ = {}; // applied when the sound arrives (or now)
    kept_views_ = {};
}

std::size_t ShapeComponent::view_strip(engine::SoundSlot slot) const noexcept
{
    return slot == engine::SoundSlot::b && sounds_[1].present ? 1u : 0u;
}

int ShapeComponent::strip_at(int y) const noexcept
{
    for (std::size_t i = 0; i < layout_.strips.size(); ++i) {
        const auto& s = layout_.strips[i];
        if (layout_.shown(i) && y >= s.top_tabs.y && y < s.bottom_tabs.bottom()) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ShapeComponent::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const int i = strip_at(e.y);
    if (i < 0 || !sounds_[static_cast<std::size_t>(i)].has_wave()) {
        Component::mouseWheelMove(e, wheel);
        return;
    }
    const auto k = static_cast<std::size_t>(i);
    const auto& wave = layout_.strips[k].wave;
    const float dy = wheel.isReversed ? -wheel.deltaY : wheel.deltaY;
    const float dx = wheel.isReversed ? -wheel.deltaX : wheel.deltaX;
    // Shift or a sideways wheel scrolls; the wheel zooms about the pointer
    // (a notch, about 0.23, is x1.3).
    if (e.mods.isShiftDown() || std::abs(dx) > std::abs(dy)) {
        const float d = std::abs(dx) > std::abs(dy) ? dx : dy;
        set_view(k, ui::scroll_view(views_[k], sounds_[k].frames, -static_cast<double>(d) * 0.5 * views_[k].span()));
        return;
    }
    const double anchor = ui::x_frame(wave, views_[k], static_cast<double>(e.x));
    set_view(k, ui::zoom_view(views_[k], sounds_[k].frames, anchor, std::pow(2.0, 1.5 * static_cast<double>(dy))));
}

void ShapeComponent::mouseMagnify(const juce::MouseEvent& e, float scale)
{
    const int i = strip_at(e.y);
    if (i < 0 || !sounds_[static_cast<std::size_t>(i)].has_wave() || !(scale > 0.0f)) {
        return;
    }
    const auto k = static_cast<std::size_t>(i);
    const double anchor = ui::x_frame(layout_.strips[k].wave, views_[k], static_cast<double>(e.x));
    set_view(k, ui::zoom_view(views_[k], sounds_[k].frames, anchor, static_cast<double>(scale)));
}

void ShapeComponent::double_tap(const juce::MouseEvent& e)
{
    // On the empty wave: the fit (S..E) <-> the whole sound.
    if (learning() || drag_.handle != ui::Handle::none) {
        return;
    }
    if (ui::hit_handle(layout_, sounds_, zone_, env(), e.x, e.y, bounds_rect()).handle != ui::Handle::none) {
        return;
    }
    const int i = ui::hit_wave(layout_, e.x, e.y);
    if (i < 0 || !sounds_[static_cast<std::size_t>(i)].has_wave()) {
        return;
    }
    const auto k = static_cast<std::size_t>(i);
    if (sounds_[k].warp_edit) {
        // Issue #191 (ADR 0209): in the WARP view a double-tap on the wave
        // adds a warp marker there (not on a marker), its beat the grid's
        // there, snapped to 1/16 (SHIFT: free); refused, the reason shows.
        if (ui::hit_warp_marker(layout_.strips[k], sounds_[k], e.x, e.y, bounds_rect()) >= 0 || warp_drag_) {
            return;
        }
        const auto slot = k == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        const auto before = sounds_[k].warp;
        const auto edit = ui::with_warp(sounds_[k], before,
                                        ui::x_frame(layout_.strips[k].wave, views_[k], static_cast<double>(e.x)),
                                        e.mods.isShiftDown());
        if (!edit.ok()) {
            flash_warp(edit.refused);
        } else if (edit.markers != before && track_ < ui::max_tracks) {
            edit_zone(ui::with_warp_markers(zone_, slot, edit.markers), {ui::sound_undo_label("WARP ADD", track_, slot), 0});
        }
        return;
    }
    if (sounds_[k].slicing) {
        // Issue #185 (ADR 0209): in SLICES a double-tap on the wave adds a
        // marker there (not on a marker; tidied, with undo).
        if (ui::hit_slice_marker(layout_.strips[k], sounds_[k], e.x, e.y, bounds_rect()) >= 0 || slice_drag_) {
            return;
        }
        const auto slot = k == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        const auto before = sounds_[k].markers;
        const auto markers =
            ui::with_marker(sounds_[k], before, ui::x_frame(layout_.strips[k].wave, views_[k], static_cast<double>(e.x)));
        if (markers != before && track_ < ui::max_tracks) {
            edit_zone(ui::with_markers(zone_, slot, markers), {ui::sound_undo_label("SLICE ADD", track_, slot), 0});
        }
        return;
    }
    set_view(k, ui::toggle_fit(views_[k], sounds_[k]));
}

// ---------------------------------------------------------------------------
// Painting

void ShapeComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::dim(theme::green));
    paint_header(g);
    for (std::size_t i = 0; i < layout_.lanes.size(); ++i) {
        paint_lane(g, i);
    }
    for (std::size_t i = 0; i < layout_.strips.size(); ++i) {
        if (layout_.shown(i) && (i == 0 || sounds_[i].present)) {
            paint_strip(g, i);
        }
    }
    text(g, readout_key_, to_juce(layout_.readout), theme::green, 15.0f);
    // Issue #444: a keymap's zones and span, beside EDIT KEYMAP in SOURCE.
    if (const auto& r = controls_->controls_layout().keymap_readout; !r.empty()) {
        const auto t = to_juce(r).withTrimmedTop(ui::shape_ctl::label_h).reduced(4, 0);
        const auto& s = sounds_[controls_->sound_view().target == engine::SoundSlot::b ? 1 : 0];
        if (s.is_keymap()) {
            text(g, str(ui::keymap_text(*s.keymap)), t, theme::lavender, 14.0f);
        }
    }
    if (const auto& r = controls_->controls_layout().edit_keymap; !r.empty()) {
        text(g, "Keymap", to_juce(r).withHeight(ui::shape_ctl::label_h), theme::green, 14.0f);
    }
}

void ShapeComponent::paint_lane(juce::Graphics& g, std::size_t i) const
{
    // Issue #444 (ADR 0466): the lane's frame (2 px while edited, with two
    // lanes), the band under the wave: its name (inverted while edited) and
    // readout; a lane without its sound: what makes one.
    const auto& lane = layout_.lanes[i];
    if (lane.frame.empty()) {
        return;
    }
    const bool two = layout_.mode == ui::ShapeMode::lanes;
    const auto& view = controls_->sound_view();
    const bool edited = (view.empty_b || view.target == engine::SoundSlot::b) == (i == 1);
    const auto frame = to_juce(lane.frame);
    g.setColour(two && edited ? theme::green : theme::dim(theme::green));
    g.drawRect(frame, two && edited ? 2 : 1);
    if (!sounds_[i].present && i == 1) {
        // B's lane (or, issue #447, the pages' strip on B) without B: a
        // dashed box over the wave's place.
        const auto& s = layout_.strips[i];
        const auto box = to_juce(s.top_tabs).getUnion(to_juce(s.bottom_tabs)).reduced(0, 6).toFloat();
        const std::array<float, 2> dash{5.0f, 5.0f};
        g.setColour(theme::dim(theme::green));
        for (const auto& l : {juce::Line<float>(box.getTopLeft(), box.getTopRight()),
                              juce::Line<float>(box.getTopRight(), box.getBottomRight()),
                              juce::Line<float>(box.getBottomRight(), box.getBottomLeft()),
                              juce::Line<float>(box.getBottomLeft(), box.getTopLeft())}) {
            g.drawDashedLine(l, dash.data(), static_cast<int>(dash.size()), 1.0f);
        }
        text(g, "NO B: REC B, KEEP B, LOAD B OR OSC B MAKES ONE", box.toNearestInt(), theme::dim(theme::green),
             15.0f, juce::Justification::centred);
    }
    if (lane.band.empty()) {
        return; // the pages' strip: its readout over the L tabs
    }
    const auto band = to_juce(lane.band);
    g.setColour(theme::dim(theme::green));
    g.fillRect(band.getX(), band.getY(), band.getWidth(), 1);
    juce::String name = lane_name_[i];
    if (two && edited) {
        name << juce::String(juce::CharPointer_UTF8("  \xc2\xb7  EDITING"));
    }
    // Issue #467 (ADR 0491): the name, then the readout, on one line.
    const auto name_r = to_juce(lane.name);
    const int name_w = std::min(name_r.getWidth(), text_width(name, 15.0f) + (two && edited ? 32 : 12));
    if (two && edited) {
        g.setColour(theme::green);
        g.fillRect(name_r.withWidth(name_w));
        text(g, name, name_r.withWidth(name_w).reduced(6, 0), theme::background, 15.0f);
    } else {
        text(g, name, name_r.withWidth(name_w).withTrimmedLeft(6), sounds_[i].present ? theme::green : theme::dim(theme::green),
             15.0f);
    }
    text(g, lane_info_[i], to_juce(lane.info).withTrimmedLeft(name_w + 18), theme::lavender, 14.0f);
}

void ShapeComponent::paint_header(juce::Graphics& g) const
{
    auto h = to_juce(layout_.header);
    text(g, "SHAPE", h.removeFromLeft(80), theme::green, 18.0f);
    g.setColour(colour_);
    g.fillRect(h.removeFromLeft(6).withSizeKeepingCentre(6, 18));
    h.removeFromLeft(8);
    text(g, number_ + "  " + name_, h.removeFromLeft(std::min(h.getWidth(), 260)), colour_, 16.0f);
    // The snap, in a lavender box (0025): FREE, or filled with the snap while
    // SHIFT is held (0126).
    const auto& s = drag_.slot == engine::SoundSlot::b && sounds_[1].present ? sounds_[1] : sounds_[0];
    if (s.present && s.shapeable) {
        const bool active = snapping();
        const auto label = str(ui::snap_text(s.snap, active));
        const int w = text_width(label, 13.0f) + 14;
        const auto box = h.removeFromLeft(w).withSizeKeepingCentre(w, 22);
        g.setColour(theme::lavender);
        if (active) {
            g.fillRect(box);
        } else {
            g.drawRect(box, 1);
        }
        text(g, label, box, active ? theme::background : theme::lavender, 13.0f, juce::Justification::centred);
        // While a marker's region is heard (issue #106): where it goes.
        if (hearing_.isNotEmpty()) {
            h.removeFromLeft(12);
            text(g, hearing_, h.removeFromLeft(std::min(h.getWidth(), text_width(hearing_, 13.0f) + 4)),
                 theme::lavender, 13.0f);
        }
    }
    // The root of the sound the controls edit: the engine's key, or the
    // zone's own for a sound without a source (issue #83).
    const auto target = controls_->target();
    const auto& keys = model_.shape().keys;
    const bool analyzing = keys[target == engine::SoundSlot::b ? 1 : 0].analyzing;
    juce::String root = str(ui::shape_root_text(zone_, keys, target));
    if (analyzing) {
        root << "  ANALYZING...";
    }
    text(g, root, h, analyzing ? theme::dim(theme::lavender) : theme::lavender, 15.0f,
         juce::Justification::centredRight);
}

void ShapeComponent::paint_strip(juce::Graphics& g, std::size_t i) const
{
    const auto& strip = layout_.strips[i];
    const auto& s = sounds_[i];
    const auto wave = to_juce(strip.wave);
    const auto bounds = bounds_rect();
    // The wave's frame: thin lines above and below (40%).
    g.setColour(theme::dim(theme::green));
    g.fillRect(wave.getX(), wave.getY(), wave.getWidth(), 1);
    g.fillRect(wave.getX(), wave.getBottom() - 1, wave.getWidth(), 1);
    if (!s.present) {
        text(g, i == 1 ? "B: EMPTY" : "NO SOUND", wave.reduced(8, 0), theme::dim(theme::lavender), 14.0f);
        return;
    }
    if (s.is_speech()) {
        return; // issue #353: its panel is over it
    }
    if (s.is_osc()) {
        // Issue #169 (ADR 0191): an oscillator has no frames: one cycle of
        // its wave, its name under it; no S / E, loop, envelope or view.
        const auto& w = waves_[i];
        if (w.image.isValid()) {
            g.setOpacity(1.0f);
            g.drawImage(w.image, wave.getX(), wave.getY(), wave.getWidth(), wave.getHeight(), 0, 0,
                        w.image.getWidth(), w.image.getHeight());
        }
        return;
    }
    if (s.is_keymap()) {
        // Issue #199 (ADR 0223): a keymap has no frames of its own: its key-
        // span bar, the zones and span under it, the keys sounding lit; no S /
        // E, loop, envelope or view (read-only until the keymap editor).
        const auto& w = waves_[i];
        if (w.image.isValid()) {
            g.setOpacity(1.0f);
            g.drawImage(w.image, wave.getX(), wave.getY(), wave.getWidth(), wave.getHeight(), 0, 0,
                        w.image.getWidth(), w.image.getHeight());
        }
        const int keys = std::max(1, w.last_key - w.first_key + 1);
        const float kw = static_cast<float>(wave.getWidth()) / static_cast<float>(keys);
        g.setColour(theme::lavender);
        for (const auto& h : heads_[i]) {
            if (h.note < w.first_key || h.note > w.last_key) {
                continue;
            }
            const float x = static_cast<float>(wave.getX()) + (static_cast<float>(h.note - w.first_key)) * kw;
            g.fillRect(juce::Rectangle<float>(x, static_cast<float>(wave.getY()), std::max(2.0f, kw),
                                              static_cast<float>(wave.getHeight())));
        }
        return;
    }
    const auto view = ui::view_of(s);
    // Frames to x over the view, kept near the wave (a frame far off it).
    const auto xf = [&](double frame) {
        return static_cast<float>(std::clamp(ui::frame_x(strip.wave, view, frame), wave.getX() - 64.0, wave.getRight() + 64.0));
    };
    const auto& w = waves_[i];
    if (w.image.isValid()) {
        g.setOpacity(1.0f);
        g.drawImage(w.image, wave.getX(), wave.getY(), wave.getWidth(), wave.getHeight(), 0, 0, w.image.getWidth(),
                    w.image.getHeight());
    } else {
        g.setColour(theme::dim(theme::green));
        g.fillRect(wave.getX(), wave.getCentreY(), wave.getWidth(), 1);
    }
    // Outside S..E at 40% (0025): the background at 60% over the wave.
    {
        g.setColour(theme::background.withAlpha(1.0f - theme::dim_alpha));
        const auto wf = wave.toFloat();
        const float xs = std::clamp(xf(static_cast<double>(s.start)), wf.getX(), wf.getRight());
        const float xe = std::clamp(xf(static_cast<double>(s.end)), wf.getX(), wf.getRight());
        if (xs > wf.getX()) {
            g.fillRect(juce::Rectangle<float>(wf.getX(), wf.getY(), xs - wf.getX(), wf.getHeight()));
        }
        if (xe < wf.getRight()) {
            g.fillRect(juce::Rectangle<float>(xe, wf.getY(), wf.getRight() - xe, wf.getHeight()));
        }
    }
    const bool dragging_here = drag_.handle != ui::Handle::none && (drag_.slot == engine::SoundSlot::b) == (i == 1);
    // The 1/16 grid, only while SHIFT-dragging a tab in BARS or SPEED (0126):
    // 1/16s faint, beats stronger, bars strongest; 1 px fills, no paths.
    if (dragging_here && is_tab(drag_.handle) && s.snap == engine::TrimSnap::sixteenth && snapping()) {
        const juce::Colour ink[3] = {theme::lavender.withAlpha(0.18f), theme::lavender.withAlpha(0.4f),
                                     theme::lavender.withAlpha(0.8f)};
        const auto y = static_cast<float>(wave.getY());
        const auto h = static_cast<float>(wave.getHeight());
        for (const auto& line : ui::sixteenth_lines(s, view, static_cast<double>(wave.getWidth()))) {
            g.setColour(ink[static_cast<std::size_t>(line.level)]);
            g.fillRect(juce::Rectangle<float>(xf(line.frame), y, 1.0f, h));
        }
    }
    // Issue #191: in the WARP view the beat grid along the warp map (1/16s
    // faint, beats stronger, bars strongest), bending through the markers.
    if (s.warp_edit) {
        const juce::Colour ink[3] = {theme::lavender.withAlpha(0.14f), theme::lavender.withAlpha(0.32f),
                                     theme::lavender.withAlpha(0.6f)};
        const auto y = static_cast<float>(wave.getY());
        const auto h = static_cast<float>(wave.getHeight());
        for (const auto& line : ui::warp_grid_lines(s, view, static_cast<double>(wave.getWidth()))) {
            g.setColour(ink[static_cast<std::size_t>(line.level)]);
            g.fillRect(juce::Rectangle<float>(xf(line.frame), y, 1.0f, h));
        }
    }
    // The loop: a solid bar under the wave.
    if (s.loop_on) {
        const float a = std::clamp(xf(static_cast<double>(s.loop_start)), static_cast<float>(wave.getX()), static_cast<float>(wave.getRight()));
        const float b = std::clamp(xf(static_cast<double>(s.loop_end)), static_cast<float>(wave.getX()), static_cast<float>(wave.getRight()));
        g.setColour(theme::green);
        g.fillRect(juce::Rectangle<float>(a, static_cast<float>(wave.getBottom() - ui::shape::loop_bar_h),
                                          std::max(1.0f, b - a), static_cast<float>(ui::shape::loop_bar_h)));
    }
    paint_slices(g, i); // issue #185: the markers and their keys, the slices playing lit
    paint_warp(g, i);   // issue #191: the warp markers and their beats, in the WARP view
    if (i == 0) {
        paint_envelope(g, strip);
    }
    // Playheads: a lavender line per sounding voice, its note tag and arrow.
    {
        const auto& heads = heads_[i];
        const int rows = std::max(1, (wave.getHeight() - 8) / (ui::shape::tag_h + 2));
        for (std::size_t k = 0; k < heads.size(); ++k) {
            const auto& h = heads[k];
            const float x = xf(ui::playhead_frame(s, h.position));
            if (x < static_cast<float>(wave.getX()) || x > static_cast<float>(wave.getRight())) {
                continue; // a live voice before its sound begins
            }
            g.setColour(theme::lavender);
            g.fillRect(juce::Rectangle<float>(x - 1.0f, static_cast<float>(wave.getY()), 2.0f,
                                              static_cast<float>(wave.getHeight())));
            const auto label = str(ui::playhead_tag(h));
            const int tw = text_width(label, 13.0f) + 10;
            const int ty = wave.getY() + 4 + static_cast<int>(k % static_cast<std::size_t>(rows)) * (ui::shape::tag_h + 2);
            int tx = juce::roundToInt(x) + 3;
            if (h.reverse || tx + tw > wave.getRight()) {
                tx = juce::roundToInt(x) - 3 - tw; // the tag on the side it heads to
            }
            const juce::Rectangle<int> tag(tx, ty, tw, ui::shape::tag_h);
            g.fillRect(tag);
            text(g, label, tag, theme::background, 13.0f, juce::Justification::centred);
        }
    }
    paint_overview(g, i);
    // MIDI learn (issue #97): the zoom's tag on the wave's right, the
    // scroll's on the overview, on the strip the controls edit.
    if (learning() && i == view_strip(controls_->target())) {
        paint_learn_tag(g, juce::Rectangle<int>(wave.getRight() - 60, wave.getY(), 60, std::min(wave.getHeight(), 30)),
                        std::string(ui::shape_zoom_action));
        const auto o = to_juce(strip.overview);
        paint_learn_tag(g, juce::Rectangle<int>(o.getRight() - 130, o.getY() - 8, 60, o.getHeight() + 16),
                        std::string(ui::shape_scroll_action));
    }
    // Tabs: S and E above, L below; a line from the tab across the wave.
    const auto tab = [&](ui::Handle handle, double frame, bool top, const juce::String& letter) {
        const auto r = to_juce(ui::tab_rect(strip, view, frame, top, bounds));
        const bool shown = ui::in_view(view, frame); // else pinned to the edge (issue #97)
        const float x = xf(frame);
        const bool active = dragging_here && drag_.handle == handle;
        const auto ink = s.shapeable ? theme::green : theme::dim(theme::green);
        g.setColour(ink);
        const float y0 = top ? static_cast<float>(strip.top_tabs.bottom()) : static_cast<float>(wave.getY());
        const float y1 = top ? static_cast<float>(wave.getBottom()) : static_cast<float>(strip.bottom_tabs.y);
        if (shown) {
            g.fillRect(juce::Rectangle<float>(x - 1.0f, y0, 2.0f, y1 - y0));
        }
        if (active) {
            g.fillRect(r);
        } else {
            g.setColour(theme::background);
            g.fillRect(r);
            g.setColour(ink);
            if (shown) {
                g.drawRect(r, 1);
            } else {
                theme::dashed_frame(g, r.toFloat(), 4.0f, 3.0f); // off the view: pinned, dashed
            }
        }
        // Pinned: an arrow to the side it is on.
        const juce::String shown_letter = shown ? letter : frame < view.from ? "<" + letter : letter + ">";
        text(g, shown_letter, r, active ? theme::background : ink, 18.0f, juce::Justification::centred);
        if (learning()) {
            paint_learn_tag(g, r, ui::shape_handle_action_name(handle, i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a));
        }
    };
    tab(ui::Handle::start, static_cast<double>(s.start), true, "S");
    tab(ui::Handle::end, static_cast<double>(s.end), true, "E");
    if (s.loop_on && !s.warp_edit) { // issue #191: locked in the WARP view (the bar stays)
        tab(ui::Handle::loop_start, static_cast<double>(s.loop_start), false, "L");
        tab(ui::Handle::loop_end, static_cast<double>(s.loop_end), false, "L");
    }
}

void ShapeComponent::paint_slices(juce::Graphics& g, std::size_t i) const
{
    // Issue #185 (ADR 0209): a line per marker across the wave, its key (C3,
    // C#3...) in a tab in the bottom tab row (two rows of half tabs when
    // crowded); the slice a held key plays filled; the marker dragged filled,
    // or, off the wave, dashed red ("DEL": let go and it is deleted).
    const auto& s = sounds_[i];
    if (!s.slicing || !s.has_wave() || s.markers.empty()) {
        return;
    }
    const auto& strip = layout_.strips[i];
    const auto view = ui::view_of(s);
    const auto wave = to_juce(strip.wave);
    const auto bounds = bounds_rect();
    const auto slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
    const auto xf = [&](double frame) {
        return static_cast<float>(std::clamp(ui::frame_x(strip.wave, view, frame), wave.getX() - 64.0, wave.getRight() + 64.0));
    };
    const auto n = s.markers.size();
    if (s.warp_edit) {
        // Issue #191: locked in the WARP view: faint lines only, no key tabs.
        g.setColour(theme::lavender.withAlpha(0.25f));
        for (std::size_t k = 1; k < n; ++k) {
            const auto f = static_cast<double>(s.markers[k]);
            if (ui::in_view(view, f)) {
                g.fillRect(juce::Rectangle<float>(xf(f) - 0.5f, static_cast<float>(wave.getY()), 1.0f,
                                                  static_cast<float>(wave.getHeight())));
            }
        }
        return;
    }
    std::array<bool, engine::SoundSlices::capacity> lit{};
    for (const auto& h : heads_[i]) {
        if (const auto k = ui::playing_slice(h, n); k && *k < lit.size()) {
            lit[*k] = true;
        }
    }
    // The slices playing: their span over the wave, faint.
    g.setColour(theme::lavender.withAlpha(0.18f));
    for (std::size_t k = 0; k < n && k < lit.size(); ++k) {
        if (!lit[k]) {
            continue;
        }
        const auto span = ui::slice_span(s, k);
        const float a = std::clamp(xf(static_cast<double>(span[0])), static_cast<float>(wave.getX()), static_cast<float>(wave.getRight()));
        const float b = std::clamp(xf(static_cast<double>(span[1])), static_cast<float>(wave.getX()), static_cast<float>(wave.getRight()));
        if (b > a) {
            g.fillRect(juce::Rectangle<float>(a, static_cast<float>(wave.getY()), b - a, static_cast<float>(wave.getHeight())));
        }
    }
    const bool held_here = slice_drag_ && slice_drag_->slot == slot;
    const std::size_t held = held_here && !slice_drag_->off ? slice_drag_->at : n;
    const int rows = ui::slice_tab_rows(strip, view, s.markers);
    const float size = rows > 1 ? 12.0f : 13.0f;
    for (std::size_t k = 0; k < n; ++k) {
        const auto f = static_cast<double>(s.markers[k]);
        if (!ui::in_view(view, f)) {
            continue;
        }
        const float x = xf(f);
        const bool on = k < lit.size() && lit[k];
        if (k > 0) { // S has its own line
            g.setColour(k == held ? theme::lavender : theme::lavender.withAlpha(0.6f));
            g.fillRect(juce::Rectangle<float>(x - (k == held ? 1.0f : 0.5f), static_cast<float>(wave.getY()),
                                              k == held ? 2.0f : 1.0f, static_cast<float>(wave.getHeight())));
        }
        const auto r = to_juce(ui::slice_tab_rect(strip, view, f, k, rows, bounds));
        const bool solid = on || k == held;
        g.setColour(solid ? theme::lavender : theme::background);
        g.fillRect(r);
        if (!solid) {
            g.setColour(k == 0 ? theme::dim(theme::lavender) : theme::lavender);
            g.drawRect(r, 1);
        }
        text(g, str(ui::slice_key_name(k)), r, solid ? theme::background : theme::lavender, size,
             juce::Justification::centred);
    }
    // Dragged off the wave: where it was, dashed red.
    if (held_here && slice_drag_->off) {
        const float x = xf(slice_drag_->frame);
        g.setColour(theme::alarm);
        const auto r = to_juce(ui::slice_tab_rect(strip, view, slice_drag_->frame, slice_drag_->index, 1, bounds));
        theme::dashed_frame(g, r.toFloat(), 4.0f, 3.0f);
        g.fillRect(juce::Rectangle<float>(x - 0.5f, static_cast<float>(wave.getY()), 1.0f, static_cast<float>(wave.getHeight())));
        text(g, "DEL", r, theme::alarm, 13.0f, juce::Justification::centred);
    }
}

void ShapeComponent::paint_warp(juce::Graphics& g, std::size_t i) const
{
    // Issue #191 (ADR 0209, 0218): in the WARP view a line per warp marker
    // at its source frame across the wave and its beat ("2.3") in a tab in
    // the bottom tab row (two rows of half tabs when crowded); a marker not
    // in use (out of order, outside S..E ...) dim and dashed; the one held
    // filled, its tab following the pointer: dashed red with its beat when
    // refused, or "DEL" off the wave.
    const auto& s = sounds_[i];
    if (!s.warp_edit || !s.has_wave()) {
        return;
    }
    const auto& strip = layout_.strips[i];
    const auto view = ui::view_of(s);
    const auto wave = to_juce(strip.wave);
    const auto bounds = bounds_rect();
    const auto slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
    const auto xf = [&](double frame) {
        return static_cast<float>(std::clamp(ui::frame_x(strip.wave, view, frame), wave.getX() - 64.0, wave.getRight() + 64.0));
    };
    const auto& m = s.warp;
    const auto why = ui::warp_refusals(s, m);
    const bool held_here = warp_drag_ && warp_drag_->slot == slot;
    const std::size_t held = held_here && !warp_drag_->off ? warp_drag_->index : m.size();
    const int rows = ui::warp_tab_rows(strip, view, m);
    const float size = rows > 1 ? 12.0f : 13.0f;
    for (std::size_t k = 0; k < m.size(); ++k) {
        const auto f = static_cast<double>(m[k].source);
        if (!ui::in_view(view, f)) {
            continue;
        }
        const bool used = k < why.size() && why[k] == engine::WarpRefusal::none;
        const float x = xf(f);
        const auto line_ink = k == held ? theme::lavender : used ? theme::lavender.withAlpha(0.75f) : theme::dim(theme::lavender);
        g.setColour(line_ink);
        g.fillRect(juce::Rectangle<float>(x - (k == held ? 1.0f : 0.5f), static_cast<float>(wave.getY()),
                                          k == held ? 2.0f : 1.0f, static_cast<float>(wave.getHeight())));
        if (k == held) {
            continue; // its tab follows the pointer (below)
        }
        const auto r = to_juce(ui::warp_tab_rect(strip, view, f, k, rows, bounds));
        g.setColour(theme::background);
        g.fillRect(r);
        const auto ink = used ? theme::lavender : theme::dim(theme::lavender);
        g.setColour(ink);
        if (used) {
            g.drawRect(r, 1);
        } else {
            theme::dashed_frame(g, r.toFloat(), 4.0f, 3.0f);
        }
        text(g, str(ui::warp_beat_text(m[k].beat, s.beats_per_bar)), r, ink, size, juce::Justification::centred);
    }
    if (held_here) {
        const auto& d = *warp_drag_;
        const auto r = to_juce(ui::warp_tab_rect(strip, view, d.tab_frame, 0, 1, bounds));
        if (d.off || d.refused != engine::WarpRefusal::none) {
            g.setColour(theme::background);
            g.fillRect(r);
            g.setColour(theme::alarm);
            theme::dashed_frame(g, r.toFloat(), 4.0f, 3.0f);
            text(g, d.off ? juce::String("DEL") : str(ui::warp_beat_text(d.beat, s.beats_per_bar)), r, theme::alarm,
                 13.0f, juce::Justification::centred);
        } else {
            g.setColour(theme::lavender);
            g.fillRect(r);
            text(g, str(ui::warp_beat_text(d.beat, s.beats_per_bar)), r, theme::background, 13.0f,
                 juce::Justification::centred);
        }
    }
}

void ShapeComponent::paint_overview(juce::Graphics& g, std::size_t i) const
{
    // The whole sound (issue #97): a 20% band, S..E at 40%, the loop solid,
    // the visible range framed in lavender (a few rectangles).
    const auto& s = sounds_[i];
    const auto o = to_juce(layout_.strips[i].overview).toFloat();
    if (o.isEmpty() || s.frames <= 0) {
        return;
    }
    const auto ox = [&](double frame) {
        return static_cast<float>(ui::frame_x(layout_.strips[i].overview, s.frames, frame));
    };
    g.setColour(theme::green.withAlpha(0.2f));
    g.fillRect(o);
    g.setColour(theme::dim(theme::green));
    const float xs = ox(static_cast<double>(s.start));
    const float xe = ox(static_cast<double>(s.end));
    g.fillRect(juce::Rectangle<float>(xs, o.getY(), std::max(1.0f, xe - xs), o.getHeight()));
    if (s.loop_on) {
        g.setColour(theme::green);
        const float a = ox(static_cast<double>(s.loop_start));
        const float b = ox(static_cast<double>(s.loop_end));
        g.fillRect(juce::Rectangle<float>(a, o.getBottom() - 2.0f, std::max(1.0f, b - a), 2.0f));
    }
    const auto v = ui::view_of(s);
    const float a = ox(v.from);
    const float b = std::max(a + 3.0f, ox(v.to));
    const juce::Rectangle<float> r(a, o.getY(), b - a, o.getHeight());
    g.setColour(theme::lavender);
    g.fillRect(r.withWidth(1.5f));
    g.fillRect(r.withLeft(r.getRight() - 1.5f));
    g.fillRect(r.withHeight(1.0f));
    g.fillRect(r.withTop(r.getBottom() - 1.0f));
}

void ShapeComponent::paint_envelope(juce::Graphics& g, const ui::WaveStripLayout& strip) const
{
    const auto& s = sounds_[0];
    const auto view_env = env();
    const bool pitch = view_env == ui::EnvView::pitch; // issue #358
    const auto geo = ui::view_env_geometry(zone_, view_env, s);
    const auto pt = [&](const std::array<double, 2>& p) {
        return juce::Point<float>(static_cast<float>(std::clamp(ui::frame_x(strip.wave, ui::view_of(s), p[0]), -1e5, 1e5)),
                                  static_cast<float>(ui::level_y(strip.wave, p[1])));
    };
    {
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(to_juce(strip.wave));
        // ADR 0134: cut at E (the loop off), the part past E at 40%, like
        // the wave outside S..E.
        const auto stroke = [&](const ui::EnvelopeGeometry& eg, std::size_t from, std::size_t to, juce::Colour c,
                                float width) {
            juce::Path path;
            for (std::size_t k = from; k < to; ++k) {
                const auto p = pt(eg.points[k]);
                if (k == from) {
                    path.startNewSubPath(p);
                } else {
                    path.lineTo(p);
                }
            }
            g.setColour(c);
            g.strokePath(path, juce::PathStrokeType(width));
        };
        const auto curve = [&](const ui::EnvelopeGeometry& eg, juce::Colour heard_ink, juce::Colour past_ink,
                               float width) {
            const std::size_t heard = eg.cut ? eg.cut_index + 1 : eg.points.size();
            stroke(eg, 0, heard, heard_ink, width);
            if (eg.cut) {
                stroke(eg, eg.cut_index, eg.points.size(), past_ink, width);
            }
        };
        // Issue #152: the other envelopes ghosted behind (thin, faint, no
        // handles), cut at E by the same rule; issue #171: two of them.
        for (const auto other : ui::other_envs(view_env)) {
            const auto ghost = ui::envelope_geometry(ui::shape_envelope(zone_, other), s, 12);
            curve(ghost, theme::lavender.withAlpha(0.28f), theme::lavender.withAlpha(0.14f), 1.0f);
        }
        // Issue #171: FM's at AMOUNT 0 (off) is drawn dim, as its tiles.
        // Issue #358: the pitch envelope's at PITCH OFF too (flat).
        const bool off = (view_env == ui::EnvView::fm && !zone_.fm.on()) || (pitch && !zone_.pitch_env.on());
        if (pitch) {
            // Issue #358: 0 semitones across the middle, and a thin line from
            // the fall's start to the handle (PITCH's level, P.DECAY's time).
            g.setColour(theme::lavender.withAlpha(0.28f));
            const auto zero = pt({0.0, ui::pitch_level(0.0)}).y;
            g.fillRect(static_cast<float>(strip.wave.x), zero - 0.5f, static_cast<float>(strip.wave.w), 1.0f);
            const auto corner = pt(geo.d);
            g.drawLine({pt(geo.a), corner}, 1.0f);
            g.drawLine({corner, {corner.x, zero}}, 1.0f);
        }
        curve(geo, off ? theme::dim(theme::lavender) : theme::lavender, theme::dim(theme::lavender), 2.0f);
    }
    const auto handle = [&](const std::array<double, 2>& p, ui::Handle h, const char* letter) {
        if (!ui::in_view(ui::view_of(s), p[0])) {
            return; // off the view (issue #97): the tabs pin, the envelope's handles hide
        }
        const auto c = ui::envelope_handle_centre(strip.wave, ui::view_of(s), p, bounds_rect());
        const int r = ui::shape::env_handle / 2;
        const juce::Rectangle<int> box(c[0] - r, c[1] - r, ui::shape::env_handle, ui::shape::env_handle);
        const bool active = drag_.handle == h;
        // Past E (ADR 0134): drawn dim, still grabbed; the one held stays filled.
        const auto ink = ui::past_e(geo, p) && !active ? theme::dim(theme::lavender) : theme::lavender;
        if (active) {
            g.setColour(ink);
            g.fillRect(box);
        } else {
            g.setColour(theme::background);
            g.fillRect(box);
            g.setColour(ink);
            g.drawRect(box, 1);
        }
        text(g, letter, box, active ? theme::background : ink, 14.0f, juce::Justification::centred);
        if (learning()) {
            paint_learn_tag(g, box, ui::shape_handle_action_name(h, engine::SoundSlot::a, view_env), true);
        }
    };
    // A last, on top: where handles meet (a short attack, no decay) a press
    // grabs A first.
    // "CUT AT E" (ADR 0134): beside E's line at the level E cuts the curve,
    // while cut and E is in view; under the handles (they are grabbed).
    {
        const juce::String label(ui::cut_tag_text.data(), ui::cut_tag_text.size());
        if (const auto tag = ui::cut_tag_rect(strip.wave, ui::view_of(s), geo, text_width(label, 13.0f))) {
            const auto r = to_juce(*tag);
            g.setColour(theme::lavender);
            g.fillRect(r);
            text(g, label, r, theme::background, 13.0f, juce::Justification::centred);
        }
    }
    if (pitch) {
        handle(geo.d, ui::Handle::pitch, "P");
        return;
    }
    handle(geo.r, ui::Handle::release, "R");
    handle(geo.d, ui::Handle::decay, "D");
    handle(geo.a, ui::Handle::attack, "A");
}

} // namespace pun::app

namespace pun::app {

void ShapeComponent::paint_learn_tag(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action,
                                     bool below) const
{
    // While learning (issue #83): a lavender frame on the handle waiting for a
    // MIDI control, and its tag (or "+") in a box under it.
    juce::String tag;
    if (mapping_ != nullptr) {
        if (const auto t = ui::learned_tag(*mapping_, action)) {
            tag = str(*t);
        }
    }
    g.setColour(theme::lavender);
    if (learn_->marked() == action) {
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+");
    // Inside a tab at its bottom; under an envelope handle (its letter stays readable).
    const juce::Rectangle<int> box(r.getX(), below ? r.getBottom() + 1 : r.getBottom() - 13,
                                   std::max(r.getWidth(), 7 * label.length() + 6), 13);
    if (tag.isNotEmpty()) {
        g.fillRect(box);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        g.drawRect(box, 1);
    }
    g.setFont(theme::font(10.0f));
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

} // namespace pun::app
