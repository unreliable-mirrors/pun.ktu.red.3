// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "TopBar.h"

#include "Shortcut.h"
#include "TextCache.h"
#include "UiClock.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <pun/ui/mapping_list.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

using ui::BarPart;
using ui::BarWidth;

namespace {

constexpr double panic_hold_ms = 1000.0; // 0066, 0094: a 1 s hold is PANIC HOLD
constexpr double vis_hold_ms = 500.0;    // 0076, issue #89: a held VIS opens the VIS strip
constexpr double peak_hold_ms = 2000.0;
constexpr int clip_zone = 40;            // MASTER's CLIP latch, at its right
constexpr int done_zone = 56;            // the learn strip's DONE
constexpr int forget_zone = 76;          // and FORGET
constexpr int offer_zone = 104;          // the recovery offer's RECOVER and DISCARD (issue #142)
constexpr int offer_zone_compact = 84;   //   below 1366
constexpr int action_zone = 152;         // a message's button (OPEN FOLDER, issue #160)
constexpr int action_zone_compact = 128; //   below 1366
constexpr int set_menu_id = 10;          // the set menu's NEW, OPEN..., SAVE, SAVE AS... (issue #140)
constexpr int recent_clear_id = 39;      // OPEN RECENT's CLEAR LIST (issue #141)
constexpr int recent_menu_id = 40;       // and its entries, newest first
constexpr int feedback_menu_id = 70;     // MANUAL ... OPEN LOG FOLDER (issue #382)

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

const char* b(bool v)
{
    return v ? "1" : "0";
}

juce::String padded(int value, int digits)
{
    return juce::String(value).paddedLeft('0', digits);
}

// The bar action a part performs ("" for readouts and the parts with their
// own taps).
std::string_view action_of(BarPart part) noexcept
{
    switch (part) {
    case BarPart::view_a:
    case BarPart::view_b: return ui::bar_action::view;
    case BarPart::play: return ui::bar_action::play;
    case BarPart::stop: return ui::bar_action::stop;
    case BarPart::tempo_down: return ui::bar_action::tempo_down;
    case BarPart::tempo_up: return ui::bar_action::tempo_up;
    case BarPart::tap: return ui::bar_action::tap;
    case BarPart::meter: return ui::bar_action::meter;
    case BarPart::launch_q: return ui::bar_action::launch_q; // ADR 0404
    case BarPart::click: return ui::bar_action::click;
    case BarPart::vis: return ui::bar_action::vis;
    case BarPart::panic: return ui::bar_action::panic;
    case BarPart::help: return ui::bar_action::help; // issue #366
    default: return {};
    }
}

void dashed_rect(juce::Graphics& g, juce::Rectangle<float> r, float on, float off, float thickness = 1.0f)
{
    theme::dashed_frame(g, r, on, off, thickness); // filled, not stroked (issue #96)
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setColour(c); // callers may draw on in it
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.75f, c);
}

float meter_normal(float peak)
{
    if (peak <= 0.0f) {
        return 0.0f;
    }
    const float db = 20.0f * std::log10(peak);
    return std::clamp((db + 48.0f) / 48.0f, 0.0f, 1.0f); // -48..0 dB
}

juce::String db_text(float peak)
{
    if (peak <= 0.00001f) {
        return "-INF";
    }
    const float db = 20.0f * std::log10(peak);
    return (db > 0.0f ? "+" : "") + juce::String(db, 1);
}

juce::String clock_text(double ms)
{
    const auto total = static_cast<int>(ms / 1000.0);
    return padded(total / 60, 2) + ":" + padded(total % 60, 2);
}

// The popup set menu in the bar's look: 44 px rows, green on violet-black.
class MenuLook final : public juce::LookAndFeel_V4 {
public:
    MenuLook()
    {
        setColour(juce::PopupMenu::backgroundColourId, theme::background);
        setColour(juce::PopupMenu::textColourId, theme::green);
        setColour(juce::PopupMenu::headerTextColourId, theme::lavender);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, theme::green);
        setColour(juce::PopupMenu::highlightedTextColourId, theme::background);
    }
    juce::Font getPopupMenuFont() override { return theme::font(17.0f); }
    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override
    {
        g.fillAll(theme::background);
        theme::draw_frame(g, {0, 0, width, height}, theme::green);
    }
};

constexpr int set_menu_width = 420;  // the logo menu
constexpr int help_menu_width = 300; // the ? held (issue #382)
constexpr int menu_item_height = 44;

} // namespace

// ---------------------------------------------------------------------------
// A menu drawn as it opens, MANUAL lit, for the demo states (issue
// #382): a real menu closes at once while the app is not in front, which a
// snapshot run never is.

class TopBarComponent::MenuPicture final : public juce::Component {
public:
    MenuPicture(const juce::PopupMenu& menu, juce::LookAndFeel& look, int min_width) : look_(look)
    {
        setInterceptsMouseClicks(false, false);
        options_ = juce::PopupMenu::Options().withStandardItemHeight(menu_item_height);
        int width = min_width;
        int y = 2;
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
            const auto& item = it.getItem();
            int w = 0;
            int h = 0;
            if (item.isSectionHeader) {
                look_.getIdealPopupMenuSectionHeaderSizeWithOptions(item.text, -1, w, h, options_);
            } else {
                look_.getIdealPopupMenuItemSizeWithOptions(item.text, item.isSeparator, menu_item_height, w, h,
                                                           options_);
            }
            width = std::max(width, w);
            rows_.push_back({item, y, h});
            y += h;
        }
        setSize(width, y + 2);
    }

    void paint(juce::Graphics& g) override
    {
        look_.drawPopupMenuBackgroundWithOptions(g, getWidth(), getHeight(), options_);
        for (const auto& r : rows_) {
            const juce::Rectangle<int> area(0, r.y, getWidth(), r.h);
            if (r.item.isSectionHeader) {
                look_.drawPopupMenuSectionHeaderWithOptions(g, area, r.item.text, options_);
                continue;
            }
            const bool highlight = r.item.itemID == feedback_menu_id; // MANUAL
            look_.drawPopupMenuItemWithOptions(g, area, highlight, r.item, options_);
        }
    }

private:
    struct Row {
        juce::PopupMenu::Item item;
        int y;
        int h;
    };
    juce::LookAndFeel& look_;
    juce::PopupMenu::Options options_;
    std::vector<Row> rows_;
};

// ---------------------------------------------------------------------------
// BarTile

BarTile::BarTile(TopBarComponent& owner, ui::BarPart part) : owner_(owner), part_(part)
{
    if (!ui::is_pressable(part)) {
        setInterceptsMouseClicks(false, false);
    }
}

void BarTile::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void BarTile::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void BarTile::pointer_down(const juce::MouseEvent& e)
{
    down_ = true;
    repaint();
    owner_.part_pressed(part_, e.position.x);
}

void BarTile::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release)
{
    down_ = false;
    repaint();
    owner_.part_released(part_);
}

// ---------------------------------------------------------------------------
// The typing capture: focused only while a tempo is typed, it takes every
// key (so nothing plays) and hands the focus back at Enter or Esc.

class TopBarComponent::KeyCapture final : public juce::Component {
public:
    explicit KeyCapture(TopBarComponent& owner) : owner_(owner)
    {
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(false);
        setInterceptsMouseClicks(false, false);
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (window_placement::is_window_key(key)) {
            return false; // Alt+Enter and Alt+F4 go on to the frame (issues #99, #374)
        }
        owner_.typing_key(key);
        return true;
    }

    void focusLost(FocusChangeType) override
    {
        if (owner_.typing_.active()) {
            owner_.end_typing(false); // focus went elsewhere (another window)
        }
    }

private:
    TopBarComponent& owner_;
};

// ---------------------------------------------------------------------------
// TopBarComponent

TopBarComponent::TopBarComponent(ui::ViewModel& model)
    : model_(model), capture_(std::make_unique<KeyCapture>(*this)), menu_look_(std::make_unique<MenuLook>())
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    for (std::size_t i = 0; i < ui::bar_part_count; ++i) {
        tiles_[i] = std::make_unique<BarTile>(*this, static_cast<BarPart>(i));
        addChildComponent(*tiles_[i]);
    }
    addChildComponent(*capture_);
}

TopBarComponent::~TopBarComponent() = default;

void TopBarComponent::set_view(ui::View view)
{
    view_ = view;
    refresh_looks(now_ms_);
}

void TopBarComponent::set_fullscreen(bool on)
{
    if (on != fullscreen_) {
        fullscreen_ = on;
        setOpaque(!on); // full-screen: only the strip's ground is painted
        repaint();
        if (typing_.active()) {
            end_typing(false);
        }
        apply_layout();
    }
}

void TopBarComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    // The tags are part of the looks: force them to refresh.
    for (auto& t : tiles_) {
        t->set_look({});
    }
    refresh_looks(now_ms_);
}

void TopBarComponent::set_keys(ui::KeysView keys)
{
    if (!(keys == keys_)) {
        keys_ = std::move(keys);
        refresh_looks(now_ms_);
    }
}

void TopBarComponent::post_message(const juce::String& text_in, ui::MessageKind kind)
{
    const bool was_shown = message_.shown();
    message_.post(text_in.toUpperCase().toStdString(), kind);
    if (!was_shown) {
        apply_layout(); // below 1920 the message covers KEYS
    } else {
        refresh_looks(now_ms_);
    }
}

void TopBarComponent::post_message(const juce::String& text, ui::MessageKind kind, const juce::String& action,
                                   std::function<void()> on_action)
{
    action_text_ = action.toUpperCase();
    action_fn_ = std::move(on_action);
    action_serial_ = message_.serial() + 1; // the serial the post below gives
    post_message(text, kind);
}

juce::String TopBarComponent::message_action() const
{
    const bool shown = message_.shown() && message_.serial() == action_serial_ && action_text_.isNotEmpty() &&
                       !learn_.on() && !offer_shown_;
    return shown ? action_text_ : juce::String();
}

juce::Range<int> TopBarComponent::message_action_button() const
{
    if (message_action().isEmpty()) {
        return {};
    }
    const int w = layout_[BarPart::message].w;
    const int zone = layout_.width_class == ui::BarWidth::compact ? action_zone_compact : action_zone;
    return {w - zone, w};
}

void TopBarComponent::show_offer(const juce::String& text, bool can_recover)
{
    offer_text_ = text.toUpperCase();
    offer_can_recover_ = can_recover;
    offer_serial_ = message_.serial();
    const bool was = offer_shown_;
    offer_shown_ = true;
    if (!was) {
        apply_layout(); // below 1920 it covers KEYS, as a message
    } else {
        refresh_looks(now_ms_);
    }
}

void TopBarComponent::hide_offer()
{
    if (!offer_shown_) {
        return;
    }
    offer_shown_ = false;
    offer_text_.clear();
    sync_layout(now_ms_);
}

juce::Range<int> TopBarComponent::offer_button(bool recover) const
{
    const int w = layout_[BarPart::message].w;
    const int zone = layout_.width_class == ui::BarWidth::compact ? offer_zone_compact : offer_zone;
    if (!offer_shown_ || (recover && !offer_can_recover_)) {
        return {};
    }
    return recover ? juce::Range<int>(w - 2 * zone, w - zone) : juce::Range<int>(w - zone, w);
}

void TopBarComponent::set_set_name(const juce::String& name, bool dirty)
{
    if (name != set_name_ || dirty != set_dirty_) {
        set_name_ = name;
        set_dirty_ = dirty;
        refresh_looks(now_ms_);
    }
}

void TopBarComponent::set_learn(bool on)
{
    if (on == learn_.on()) {
        return;
    }
    if (on) {
        learn_.start();
    } else {
        learn_.stop();
    }
    clear_learn_note();
    if (on_learn_changed) {
        on_learn_changed();
    }
    apply_layout(); // the learn strip takes the message slot
}

void TopBarComponent::show_learn_note(const juce::String& heading, const juce::String& text, const juce::String& button,
                                      std::function<void()> on_button, double ms)
{
    note_heading_ = heading.toUpperCase();
    note_text_ = text.toUpperCase();
    note_button_ = button.toUpperCase();
    note_fn_ = std::move(on_button);
    note_until_ms_ = now_ms_ + ms;
    ++note_serial_;
    refresh_looks(now_ms_);
}

void TopBarComponent::clear_learn_note()
{
    if (note_text_.isEmpty() && !note_fn_) {
        return;
    }
    note_heading_.clear();
    note_text_.clear();
    note_button_.clear();
    note_fn_ = nullptr;
    note_until_ms_ = 0.0;
    ++note_serial_;
    refresh_looks(now_ms_);
}

bool TopBarComponent::learn_note_shown() const noexcept
{
    return learn_.on() && learn_.target().empty() && note_text_.isNotEmpty() && now_ms_ < note_until_ms_;
}

juce::String TopBarComponent::learn_note() const
{
    return learn_note_shown() ? note_text_ : juce::String();
}

juce::String TopBarComponent::learn_note_button() const
{
    return learn_note_shown() ? note_button_ : juce::String();
}

juce::Range<int> TopBarComponent::learn_note_button_range() const
{
    if (learn_note_button().isEmpty()) {
        return {};
    }
    const int w = layout_[BarPart::message].w;
    return {w - done_zone - forget_zone, w - done_zone};
}

void TopBarComponent::resized()
{
    apply_layout();
}

void TopBarComponent::apply_layout()
{
    ui::TopBarOptions o;
    o.width = getWidth();
    o.fullscreen = fullscreen_;
    o.alert = alert_text().isNotEmpty();
    o.message_shown = message_.shown() || learn_.on() || offer_shown_;
    o.offer = offer_shown_;
    layout_message_shown_ = o.message_shown;
    layout_offer_ = offer_shown_;
    layout_ = ui::layout_top_bar(o);
    for (std::size_t i = 0; i < ui::bar_part_count; ++i) {
        const auto& r = layout_.parts[i];
        tiles_[i]->setBounds(r.x, r.y, r.w, r.h);
        tiles_[i]->setVisible(!r.empty());
    }
    if (typing_.active()) {
        const auto& r = layout_[BarPart::tempo];
        capture_->setBounds(r.x, r.y, r.w, r.h);
    }
    for (auto& t : tiles_) {
        t->set_look({});
    }
    refresh_looks(now_ms_);
}

void TopBarComponent::sync_layout(double now_ms)
{
    // A message shown or cleared moves KEYS below 1920; the alert joins the
    // full-screen strip.
    if ((message_.shown() || learn_.on() || offer_shown_) != layout_message_shown_ || offer_shown_ != layout_offer_ ||
        (fullscreen_ && layout_[BarPart::alert].empty() == alert_text().isNotEmpty())) {
        apply_layout();
    } else {
        refresh_looks(now_ms);
    }
}

void TopBarComponent::paint(juce::Graphics& g)
{
    if (fullscreen_) {
        // Full-screen visuals (issue #89): the visuals run under the whole
        // window; only the strip has its opaque ground (0076).
        juce::Rectangle<int> strip;
        for (const auto& t : tiles_) {
            if (t->isVisible()) {
                strip = strip.isEmpty() ? t->getBounds() : strip.getUnion(t->getBounds());
            }
        }
        if (!strip.isEmpty()) {
            strip = strip.expanded(4, 2).getIntersection(getLocalBounds());
            g.setColour(theme::background);
            g.fillRect(strip);
            theme::draw_frame(g, strip, theme::dim(theme::green));
        }
        return;
    }
    g.fillAll(theme::background);
    g.setColour(theme::dim(theme::green));
    g.fillRect(0, getHeight() - 1, getWidth(), 1); // the bar's bottom edge
}

// ---------------------------------------------------------------------------
// Per frame

bool TopBarComponent::blink_on(double now_ms) const noexcept
{
    // Hard on / off, locked to the beat (0021): on for the first half.
    const double beat_ms = 60000.0 / std::max(20.0, static_cast<double>(model_.state().transport.grid_tempo_bpm));
    return now_ms - beat_ms_ < beat_ms * 0.5;
}

void TopBarComponent::tick(std::uint32_t, double now_ms)
{
    now_ms_ = now_ms;
    const auto& s = model_.state();
    const auto& tr = s.transport;
    if (tr.bar != last_bar_ || tr.beat != last_beat_) {
        last_bar_ = tr.bar;
        last_beat_ = tr.beat;
        beat_ms_ = now_ms;
    }
    // PANIC held 1 s: PANIC HOLD, once per press.
    if (panic_down_ms_ >= 0.0 && !panic_held_fired_ && now_ms - panic_down_ms_ >= panic_hold_ms) {
        panic_held_fired_ = true;
        (void)model_.panic(true);
    }
    // VIS held 500 ms: the VIS strip (issue #89), once per press.
    if (vis_down_ms_ >= 0.0 && !vis_held_fired_ && now_ms - vis_down_ms_ >= vis_hold_ms) {
        vis_held_fired_ = true;
        if (on_hold_visuals) {
            on_hold_visuals();
        }
    }
    // ? held 500 ms (the press gesture's long press): the help menu (issue #382), once per press.
    if (help_down_ms_ >= 0.0 && !help_held_fired_ && now_ms - help_down_ms_ >= ui::PressGesture::long_press_ms) {
        help_held_fired_ = true;
        show_help_menu();
    }
    // MAIN's peak readout: the highest peak, held 2 s.
    const float peak = std::max(s.master.peak[0], s.master.peak[1]);
    if (peak >= peak_hold_ || now_ms >= peak_hold_until_) {
        peak_hold_ = peak;
        peak_hold_until_ = now_ms + peak_hold_ms;
    }
    // TIME: elapsed since PLAY.
    if (tr.playing && !was_playing_) {
        play_start_ms_ = now_ms;
    }
    was_playing_ = tr.playing;
    if (tr.playing && play_start_ms_ >= 0.0) {
        elapsed_ms_ = now_ms - play_start_ms_;
    }
    learn_.tick(now_ms); // WHAT'S MAPPED?'s flash (ADR 0206)
    sync_layout(now_ms);
}

void TopBarComponent::refresh_looks(double now_ms)
{
    for (std::size_t i = 0; i < ui::bar_part_count; ++i) {
        if (tiles_[i]->isVisible()) {
            tiles_[i]->set_look(look_of(static_cast<BarPart>(i), now_ms));
        }
    }
}

juce::String TopBarComponent::learn_text(BarPart part) const
{
    const auto action = action_of(part);
    if (!learn_.on() || action.empty()) {
        return {};
    }
    juce::String t = "L";
    if (learn_.marked(action)) {
        t << "*";
    }
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            t << str(*tag);
        }
    }
    return t;
}

juce::String TopBarComponent::alert_text() const
{
    const auto& s = model_.state();
    if (s.cpu.monitor.alarm()) {
        return "CPU ALARM";
    }
    if (s.master.clip) {
        return "CLIP";
    }
    if (message_.shown() && message_.kind() == ui::MessageKind::failure) {
        return str(message_.text());
    }
    return {};
}

juce::String TopBarComponent::look_of(BarPart part, double now_ms) const
{
    const auto& s = model_.state();
    const auto& tr = s.transport;
    juce::String k;
    k << static_cast<int>(layout_.width_class) << "|" << learn_text(part) << "|";
    switch (part) {
    case BarPart::logo: k << set_name_ << b(set_dirty_); break;
    case BarPart::view_a:
    case BarPart::view_b: k << static_cast<int>(view_); break;
    case BarPart::play:
        k << b(tr.playing) << b(tr.armed) << b(tr.armed && blink_on(now_ms));
        break;
    case BarPart::position: {
        // The squares follow the grid's beat; the number is the song's (0125).
        const auto song = ui::song_position(tr);
        k << b(tr.playing) << b(tr.armed) << static_cast<int>(tr.beat) << "/" << static_cast<int>(song.bar) << "."
          << static_cast<int>(song.beat) << "/" << static_cast<int>(tr.beats_per_bar) << "/"
          << static_cast<int>(s.click.count_in_left);
        break;
    }
    case BarPart::tempo:
        // Issue #340: and where a scene's ramp goes, or the set's own tempo.
        k << juce::String(tr.tempo_bpm, 2) << str(ui::tempo_look(tr, false).label) << b(typing_.active()) << str(typing_.text())
          << b(typing_.fresh()) << b(fullscreen_);
        break;
    case BarPart::click: k << b(s.click.on) << static_cast<int>(s.click.count_in_left); break;
    case BarPart::meter: k << static_cast<int>(tr.beats_per_bar) << "/" << static_cast<int>(tr.set_beats_per_bar); break;
    case BarPart::launch_q: k << static_cast<int>(tr.launch_quantize); break;
    case BarPart::message:
        k << static_cast<int>(message_.serial()) << b(learn_.on()) << str(learn_.target()) << "|"
          << static_cast<int>(note_serial_) << b(learn_note_shown()) << b(offer_shown_)
          << b(offer_can_recover_) << offer_text_ << "|" << message_action();
        break;
    case BarPart::keys:
        for (const auto& c : keys_.chips) {
            k << static_cast<int>(c.note) << (c.computer ? "c" : "m");
        }
        k << "|" << keys_.octave << "|" << keys_.velocity;
        break;
    case BarPart::master:
        for (const float p : s.master.peak) {
            k << juce::roundToInt(meter_normal(p) * 200.0f) << ",";
        }
        k << b(s.master.clip) << db_text(peak_hold_);
        break;
    case BarPart::cpu:
        k << juce::roundToInt(s.cpu.worst * 100.0f) << "|" << static_cast<int>(s.cpu.voices) << "|"
          << static_cast<int>(s.cpu.monitor.level()) << "|" << static_cast<juce::int64>(s.cpu.monitor.alarm_dropouts());
        break;
    case BarPart::cpu_history:
        k << static_cast<int>(s.cpu.monitor.history_size()) << "|" << s.cpu.monitor.history(0);
        break;
    case BarPart::vis: k << b(fullscreen_) << b(vis_paused_); break;
    case BarPart::panic:
        k << b(panic_down_ms_ >= 0.0 && now_ms - panic_down_ms_ >= panic_hold_ms);
        break;
    case BarPart::time:
        k << static_cast<int>(elapsed_ms_ / 1000.0) << b(tr.playing)
          << juce::Time::getCurrentTime().formatted("%H:%M");
        break;
    case BarPart::scene:
        k << static_cast<int>(s.scene.playing) << "|" << static_cast<int>(s.scene.pending) << b(s.scene.launch_pending)
          << b(s.scene.stop_all_pending);
        break;
    case BarPart::alert: k << alert_text(); break;
    default: break;
    }
    return k;
}

// ---------------------------------------------------------------------------
// Input

void TopBarComponent::part_pressed(BarPart part, float x)
{
    if (typing_.active() && part != BarPart::tempo) {
        end_typing(false);
    }
    const auto& tile_bounds = layout_[part];
    switch (part) {
    case BarPart::logo:
        message_.action();
        sync_layout(now_ms_);
        show_set_menu();
        return;
    case BarPart::message:
        if (learn_.on()) {
            const bool in_button = x >= static_cast<float>(tile_bounds.w - done_zone - forget_zone);
            if (x >= static_cast<float>(tile_bounds.w - done_zone)) {
                set_learn(false); // DONE
            } else if (in_button && !learn_.target().empty() && on_forget) {
                on_forget(learn_.target()); // FORGET
            } else if (in_button && learn_note_shown() && note_button_.isNotEmpty() && note_fn_) {
                // WHAT'S MAPPED?'s FORGET, the warning's UNDO (ADR 0206).
                const auto fn = note_fn_; // it may show another note
                clear_learn_note();
                fn();
            }
        } else if (offer_shown_) {
            // The recovery offer (issue #142): DISCARD at the right, RECOVER
            // before it; the text clears a message over it.
            const int px = static_cast<int>(x);
            if (offer_button(false).contains(px) || px >= tile_bounds.w) {
                if (on_discard) {
                    on_discard();
                }
            } else if (offer_button(true).contains(px)) {
                if (on_recover) {
                    on_recover();
                }
            } else {
                message_.tap();
                sync_layout(now_ms_);
            }
        } else if (message_action().isNotEmpty() && message_action_button().contains(static_cast<int>(x))) {
            // A message's button (issue #160: OPEN FOLDER); the message stays.
            if (action_fn_) {
                const auto fn = action_fn_; // it may post a message
                fn();
            }
            refresh_looks(now_ms_);
        } else {
            message_.tap();
            apply_layout();
        }
        return;
    case BarPart::master:
        message_.action();
        if (x >= static_cast<float>(tile_bounds.w - clip_zone)) {
            model_.clear_master_clip(); // CLIP is lit until tapped (0066)
        } else if (on_open_master) {
            on_open_master(); // F4
        }
        sync_layout(now_ms_);
        return;
    case BarPart::cpu:
        model_.clear_cpu_alarm(); // ALARM is latched until tapped
        refresh_looks(now_ms_);
        return;
    case BarPart::alert:
        model_.clear_cpu_alarm();
        model_.clear_master_clip();
        message_.tap();
        apply_layout();
        return;
    case BarPart::tempo:
        if (!fullscreen_ && !typing_.active() && !learn_.on()) {
            begin_typing();
        }
        return;
    default: break;
    }
    const auto action = action_of(part);
    if (action.empty()) {
        return;
    }
    if (learn_.on()) {
        learn_.select(action); // the part to learn; the next MIDI control binds
        refresh_looks(now_ms_);
        return;
    }
    if (part == BarPart::vis && on_hold_visuals) {
        // Issue #89 (0076): a tap on VIS goes full-screen on the release; held
        // 500 ms it opens the VIS strip instead (tick()).
        vis_down_ms_ = ui_clock::now_ms();
        vis_held_fired_ = false;
        return;
    }
    if (part == BarPart::help) {
        // Issue #382 (ADR 0408): a tap on ? opens the manual on the release;
        // held 500 ms it opens the help menu beside it instead (tick()).
        help_down_ms_ = ui_clock::now_ms();
        help_held_fired_ = false;
        return;
    }
    perform(action, true, ui_clock::now_ms()); // TAP needs the press time
}

void TopBarComponent::part_released(BarPart part)
{
    if (part == BarPart::panic) {
        perform(ui::bar_action::panic, false, ui_clock::now_ms());
    }
    if (part == BarPart::vis && vis_down_ms_ >= 0.0) {
        const bool held = vis_held_fired_;
        vis_down_ms_ = -1.0;
        vis_held_fired_ = false;
        if (!held) {
            perform(ui::bar_action::vis, true, ui_clock::now_ms());
        }
    }
    if (part == BarPart::help && help_down_ms_ >= 0.0) {
        const bool held = help_held_fired_;
        help_down_ms_ = -1.0;
        help_held_fired_ = false;
        if (!held) {
            perform(ui::bar_action::help, true, ui_clock::now_ms());
        }
    }
}

void TopBarComponent::set_vis_paused(bool paused)
{
    if (paused != vis_paused_) {
        vis_paused_ = paused;
        refresh_looks(now_ms_);
    }
}

void TopBarComponent::perform(std::string_view action, bool pressed, double now_ms, bool fine)
{
    namespace a = ui::bar_action;
    if (!pressed) {
        if (action == a::panic) {
            panic_down_ms_ = -1.0;
            refresh_looks(now_ms);
        }
        return;
    }
    message_.action();
    const double tempo = model_.state().transport.tempo_bpm;
    if (action == a::play) {
        (void)model_.play();
    } else if (action == a::stop) {
        (void)model_.stop();
    } else if (action == a::play_stop) {
        (void)model_.toggle_play();
    } else if (action == a::view) {
        if (on_toggle_view) {
            on_toggle_view();
        }
    } else if (action == a::tempo_down || action == a::tempo_up) {
        (void)model_.set_tempo(ui::nudge_tempo(tempo, action == a::tempo_down ? -1 : 1, fine),
                              ui::ViewModel::TempoBy::plus_minus); // a run is one undo step (#451)
    } else if (action == a::tap) {
        if (const auto bpm = tap_.tap(now_ms)) {
            (void)model_.set_tempo(*bpm, ui::ViewModel::TempoBy::tap); // TAP: not an undo step (#451)
        }
    } else if (action == a::meter) {
        // ADR 0323: the other meter, from the grid's next bar line (a second
        // tap before it goes back).
        (void)model_.set_beats_per_bar(ui::switched_meter(model_.state().transport.set_beats_per_bar));
    } else if (action == a::launch_q) {
        // ADR 0404: the set's launch quantize, BAR -> BEAT -> NOW -> BAR.
        model_.set_launch_quantize(ui::next_launch_q(model_.state().transport.launch_quantize));
    } else if (action == a::click) {
        model_.toggle_click();
    } else if (action == a::vis) {
        if (on_toggle_visuals) {
            on_toggle_visuals();
        }
    } else if (action == a::panic) {
        (void)model_.panic(false); // at once; a 1 s hold adds PANIC HOLD
        panic_down_ms_ = now_ms;
        panic_held_fired_ = false;
    } else if (action == a::help) {
        if (on_help) {
            on_help(); // issue #366: the manual at what is on screen
        }
    }
    sync_layout(now_ms);
}

namespace {

// The tempo keys (ui::tempo_key) from a JUCE key press.
std::optional<ui::TempoKey> tempo_key(const juce::KeyPress& key)
{
    const int code = key.getKeyCode();
    const bool numpad = code == juce::KeyPress::numberPadAdd || code == juce::KeyPress::numberPadSubtract;
    const char32_t own = numpad ? (code == juce::KeyPress::numberPadAdd ? U'+' : U'-')
                         : code > 0 && code < 128 ? static_cast<char32_t>(code)
                                                  : U'\0';
    return ui::tempo_key(own, static_cast<char32_t>(key.getTextCharacter()), key.getModifiers().isShiftDown(), numpad);
}

} // namespace

bool TopBarComponent::key_pressed(const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();
    const bool repeat = std::find(held_keys_.begin(), held_keys_.end(), code) != held_keys_.end();
    if (shortcut_down(mods)) { // Cmd on a Mac (issue #269)
        if (code == 'L' || code == 'l') {
            if (!repeat) {
                held_keys_.push_back(code);
                set_learn(!learn_.on());
            }
            return true;
        }
        // SETS (issue #140): Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+Shift+S.
        if (const auto set = ui::set_shortcut(code, true, mods.isShiftDown(), mods.isAltDown())) {
            if (!repeat) {
                held_keys_.push_back(code);
                if (typing_.active()) {
                    end_typing(false);
                }
                if (on_set_command) {
                    on_set_command(*set);
                }
            }
            return true;
        }
        return false;
    }
    if (mods.isAltDown() || command_key_down(mods)) { // Ctrl on a Mac: no shortcut, no plain key
        return false;
    }
    std::string_view action;
    bool fine = false;
    if (code == juce::KeyPress::escapeKey) {
        if (learn_.on()) {
            set_learn(false);
            return true;
        }
        if (fullscreen_) {
            action = ui::bar_action::vis; // Esc leaves full-screen visuals
        } else {
            return false; // Esc Esc is PANIC, through the mapping
        }
    } else if (code == juce::KeyPress::spaceKey) {
        action = ui::bar_action::play_stop;
    } else if (code == '\\') {
        action = ui::bar_action::tap;
    } else if (code == juce::KeyPress::F11Key) {
        action = ui::bar_action::vis;
    } else if (const auto t = tempo_key(key)) { // - / + (issue #373: + is the 1.00 step)
        action = t->direction < 0 ? ui::bar_action::tempo_down : ui::bar_action::tempo_up;
        fine = t->fine;
    } else {
        return false;
    }
    if (repeat) {
        return true; // OS key repeat
    }
    held_keys_.push_back(code);
    if (typing_.active()) {
        end_typing(false);
    }
    perform(action, true, ui_clock::now_ms(), fine);
    return true;
}

void TopBarComponent::key_state_changed()
{
    std::erase_if(held_keys_, [](int code) { return !juce::KeyPress::isKeyCurrentlyDown(code); });
}

void TopBarComponent::begin_typing()
{
    message_.action();
    typing_.begin(model_.state().transport.tempo_bpm);
    sync_layout(now_ms_);
    const auto& r = layout_[BarPart::tempo];
    capture_->setBounds(r.x, r.y, r.w, r.h);
    capture_->setVisible(true);
    capture_->toFront(false);
    capture_->grabKeyboardFocus();
    refresh_looks(now_ms_);
}

void TopBarComponent::typing_key(const juce::KeyPress& key)
{
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::returnKey) {
        end_typing(true);
        return;
    }
    if (code == juce::KeyPress::escapeKey) {
        end_typing(false);
        return;
    }
    if (code == juce::KeyPress::backspaceKey) {
        typing_.backspace();
    } else {
        const auto c = key.getTextCharacter();
        if (c > 0 && c < 128) {
            (void)typing_.key(static_cast<char>(c));
        }
    }
    refresh_looks(now_ms_);
}

void TopBarComponent::end_typing(bool commit)
{
    if (!typing_.active()) {
        return;
    }
    if (commit) {
        const bool typed = !typing_.fresh();
        if (const auto bpm = typing_.commit()) {
            (void)model_.set_tempo(*bpm);
        } else if (typed) {
            post_message("TEMPO 20.00 - 300.00", ui::MessageKind::failure);
        }
    } else {
        typing_.cancel();
    }
    // The keys go back to the instrument.
    if (return_focus) {
        return_focus();
    }
    capture_->setVisible(false);
    refresh_looks(now_ms_);
}

void TopBarComponent::show_set_menu()
{
    // OPEN RECENT (issue #141): taken now; a choice opens the path shown.
    auto recent = std::make_shared<ui::RecentSetMenu>(recent_sets ? recent_sets() : ui::RecentSetMenu{});
    juce::PopupMenu menu = set_menu(recent);
    menu.showMenuAsync(menu_options(tile(BarPart::logo)).withMinimumWidth(set_menu_width),
                       [safe = juce::Component::SafePointer<TopBarComponent>(this), recent](int result) {
                           if (safe != nullptr) {
                               safe->set_menu_chosen(result, *recent);
                           }
                       });
}

juce::PopupMenu TopBarComponent::set_menu(const std::shared_ptr<ui::RecentSetMenu>& recent) const
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(menu_look_.get());
    menu.addSectionHeader("SET  " + set_name_ + (set_dirty_ ? "  (UNSAVED)" : ""));
    if (const auto& tr = model_.state().transport; tr.tempo_from_scene()) {
        // Issue #340: a scene's tempo plays; a save keeps the set's own.
        menu.addSectionHeader("THE SET'S TEMPO: " + str(ui::tempo_text(tr.own_tempo_bpm)) + " BPM");
    }
    // SETS (issue #140): above SETTINGS, each with its shortcut.
    const auto entries = ui::set_menu_entries(set_menu_state ? set_menu_state() : ui::SetMenuState{});
    const auto add_entry = [&](const ui::SetMenuEntry& e) {
        juce::PopupMenu::Item item(str(e.label));
        item.itemID = set_menu_id + static_cast<int>(e.command);
        item.shortcutKeyDescription = str(e.shortcut);
        item.isEnabled = e.enabled && static_cast<bool>(on_set_command);
        menu.addItem(std::move(item));
    };
    for (const auto& e : entries) {
        if (e.command == ui::SetCommand::from_set) {
            continue; // after OPEN RECENT (issue #450)
        }
        add_entry(e);
        if (e.command == ui::SetCommand::open && recent_sets) {
            // After OPEN...: the last sets, a missing one greyed, CLEAR LIST.
            juce::PopupMenu sub;
            sub.setLookAndFeel(menu_look_.get());
            for (std::size_t i = 0; i < recent->items.size(); ++i) {
                const auto& r = recent->items[i];
                sub.addItem(recent_menu_id + static_cast<int>(i), str(r.label),
                            e.enabled && !r.missing && static_cast<bool>(on_open_recent));
            }
            if (!recent->items.empty()) {
                sub.addSeparator();
            }
            sub.addItem(recent_clear_id, "CLEAR LIST", recent->clear_enabled && static_cast<bool>(on_clear_recent));
            menu.addSubMenu("OPEN RECENT", std::move(sub), e.enabled);
        }
        if (e.command == ui::SetCommand::open) {
            add_entry(entries[static_cast<std::size_t>(ui::SetCommand::from_set)]); // FROM SET... (issue #450)
        }
    }
    menu.addSeparator();
    menu.addItem(1, "SETTINGS: AUDIO, MIDI, CUE");
    menu.addItem(2, "MIDI LEARN   " + shortcut_label("L"), true, learn_.on());
    menu.addItem(4, "MAPPINGS...", static_cast<bool>(on_open_mappings)); // ADR 0206
    menu.addItem(3, "UTILITY WINDOW");
    // Issue #382 (ADR 0408): help and feedback, last; ABOUT... above them
    // (issue #401, ADR 0421: it replaced LICENCE..., issue #210).
    menu.addSeparator();
    menu.addItem(5, "ABOUT...", static_cast<bool>(on_open_about));
    add_feedback_items(menu);
    return menu;
}

juce::StringArray TopBarComponent::set_menu_texts() const
{
    juce::StringArray out;
    const auto menu = set_menu(std::make_shared<ui::RecentSetMenu>(recent_sets ? recent_sets() : ui::RecentSetMenu{}));
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
        const auto& item = it.getItem();
        if (!item.isSeparator) {
            out.add(item.text);
        }
    }
    return out;
}

bool TopBarComponent::choose_set_menu(const juce::String& text)
{
    const auto recent = std::make_shared<ui::RecentSetMenu>(recent_sets ? recent_sets() : ui::RecentSetMenu{});
    const auto menu = set_menu(recent);
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
        const auto& item = it.getItem();
        if (item.text == text && item.isEnabled && item.itemID != 0) {
            set_menu_chosen(item.itemID, *recent);
            return true;
        }
    }
    return false;
}

void TopBarComponent::set_menu_chosen(int result, const ui::RecentSetMenu& recent)
{
    if (feedback_chosen(result)) {
        return;
    }
    const auto recent_index = static_cast<std::size_t>(result - recent_menu_id);
    if (result >= recent_menu_id && recent_index < recent.items.size()) {
        if (return_focus) {
            return_focus();
        }
        if (on_open_recent) {
            on_open_recent(recent.items[recent_index].path);
        }
        return;
    }
    if (result == recent_clear_id) {
        if (on_clear_recent) {
            on_clear_recent();
        }
        if (return_focus) {
            return_focus();
        }
        return;
    }
    if (result >= set_menu_id && result < set_menu_id + static_cast<int>(ui::set_command_count)) {
        if (return_focus) {
            return_focus();
        }
        if (on_set_command) {
            on_set_command(static_cast<ui::SetCommand>(result - set_menu_id));
        }
        return;
    }
    if (result == 1 && on_open_settings) {
        on_open_settings();
    } else if (result == 2) {
        set_learn(!learn_.on());
    } else if (result == 3 && on_open_utility) {
        on_open_utility();
    } else if (result == 4 && on_open_mappings) {
        on_open_mappings(); // the panel takes the keys
        return;
    } else if (result == 5 && on_open_about) {
        on_open_about(); // issue #401: the panel takes the keys
        return;
    }
    if (result != 1 && result != 3 && return_focus) {
        return_focus();
    }
}

// The ? held (issue #382, ADR 0408): the logo menu's five help items, beside
// the tile.
void TopBarComponent::show_help_menu()
{
    help_menu().showMenuAsync(menu_options(tile(BarPart::help)).withMinimumWidth(help_menu_width),
                              [safe = juce::Component::SafePointer<TopBarComponent>(this)](int result) {
                                  if (safe != nullptr && !safe->feedback_chosen(result) && safe->return_focus) {
                                      safe->return_focus(); // dismissed
                                  }
                              });
}

juce::PopupMenu TopBarComponent::help_menu() const
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(menu_look_.get());
    add_feedback_items(menu);
    return menu;
}

void TopBarComponent::show_menu_picture(bool help, juce::Component& parent)
{
    auto& target = tile(help ? BarPart::help : BarPart::logo);
    const auto menu = help ? help_menu() : set_menu(std::make_shared<ui::RecentSetMenu>(
                                               recent_sets ? recent_sets() : ui::RecentSetMenu{}));
    menu_picture_ = std::make_unique<MenuPicture>(menu, *menu_look_, help ? help_menu_width : set_menu_width);
    // Under the tile, its left edge on the tile's (kept on screen), as the menu opens.
    const auto at = parent.getLocalArea(&target, target.getLocalBounds());
    auto bounds = menu_picture_->getBounds().withPosition(at.getX(), at.getBottom());
    bounds.setX(std::min(bounds.getX(), parent.getWidth() - bounds.getWidth()));
    menu_picture_->setBounds(bounds);
    parent.addAndMakeVisible(*menu_picture_);
}

juce::PopupMenu::Options TopBarComponent::menu_options(juce::Component& target) const
{
    auto options = juce::PopupMenu::Options().withTargetComponent(&target).withStandardItemHeight(44);
    if (menu_parent != nullptr) {
        options = options.withParentComponent(menu_parent); // a demo state: inside the frame's snapshot
    }
    return options;
}

void TopBarComponent::add_feedback_items(juce::PopupMenu& menu) const
{
    const bool available = static_cast<bool>(on_feedback);
    for (const auto& e : ui::feedback_entries()) {
        menu.addItem(feedback_menu_id + static_cast<int>(e.item), str(e.label), available);
    }
}

bool TopBarComponent::feedback_chosen(int result)
{
    const auto index = static_cast<std::size_t>(result - feedback_menu_id);
    if (result < feedback_menu_id || index >= ui::feedback_entries().size()) {
        return false;
    }
    if (return_focus) {
        return_focus();
    }
    if (on_feedback) {
        on_feedback(ui::feedback_entries()[index].item);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Painting

void TopBarComponent::paint_part(juce::Graphics& g, const BarTile& t)
{
    g.fillAll(theme::background);
    const auto r = t.getLocalBounds();
    const bool down = t.down();
    const auto& s = model_.state();
    const bool narrow = layout_.width_class <= BarWidth::medium;
    switch (t.part()) {
    case BarPart::logo: paint_logo(g, r); break;
    case BarPart::view_a:
    case BarPart::view_b: paint_view(g, r, t.part(), down); break;
    case BarPart::play: paint_play(g, r, down); break;
    case BarPart::stop: paint_word(g, r, "STOP", false, down, theme::green); break;
    case BarPart::position: paint_position(g, r); break;
    case BarPart::tempo_down: paint_word(g, r, "-", false, down, theme::green); break;
    case BarPart::tempo: paint_tempo(g, r); break;
    case BarPart::tempo_up: paint_word(g, r, "+", false, down, theme::green); break;
    case BarPart::tap: paint_word(g, r, "TAP", false, down, theme::green); break;
    case BarPart::meter: paint_meter(g, r); break;
    case BarPart::launch_q: paint_launch_q(g, r, down); break;
    case BarPart::click: {
        paint_word(g, r, narrow ? "CLK" : "CLICK", s.click.on, down, theme::green);
        if (s.click.count_in_left > 0) {
            text(g, "IN " + juce::String(static_cast<int>(s.click.count_in_left)), r.reduced(4, 2).removeFromBottom(12),
                 s.click.on ? theme::background : theme::green, 11.0f, juce::Justification::centred);
        }
        break;
    }
    case BarPart::sync: {
        // SYNC: INT until 0012's sync arrives; dotted, not pressable yet.
        g.setColour(theme::dim(theme::green));
        dashed_rect(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f);
        auto in = r.reduced(6, 3);
        text(g, "SYNC", in.removeFromTop(13), theme::dim(theme::green), 11.0f);
        text(g, "INT", in, theme::dim(theme::green), 17.0f);
        break;
    }
    case BarPart::message: paint_message(g, r); break;
    case BarPart::help: paint_word(g, r, "?", false, down, theme::lavender); break; // issue #366: the manual
    case BarPart::keys: paint_keys(g, r); break;
    case BarPart::master: paint_master(g, r); break;
    case BarPart::cpu_history: paint_cpu_history(g, r); break;
    case BarPart::cpu: paint_cpu(g, r); break;
    case BarPart::vis: // VIS || when the GPU budget froze the visuals (issue #89, 0076)
        paint_word(g, r, vis_paused_ ? juce::String("VIS ||") : juce::String("VIS"), fullscreen_, down, theme::lavender);
        break;
    case BarPart::panic: {
        const bool held = panic_down_ms_ >= 0.0 && now_ms_ - panic_down_ms_ >= panic_hold_ms;
        paint_word(g, r, held ? "HOLD" : "PANIC", false, down, theme::green);
        break;
    }
    case BarPart::time: paint_time(g, r); break;
    case BarPart::scene: paint_scene(g, r); break;
    case BarPart::alert: paint_alert(g, r); break;
    case BarPart::count: break;
    }
    paint_learn(g, r, t.part());
}

void TopBarComponent::paint_word(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& word, bool lit,
                                 bool down, juce::Colour colour) const
{
    if (lit || down) {
        g.setColour(colour);
        g.fillRect(r);
        text(g, word, r.reduced(4, 2), theme::background, 18.0f, juce::Justification::centred);
    } else {
        theme::draw_frame(g, r, colour);
        text(g, word, r.reduced(4, 2), colour, 18.0f, juce::Justification::centred);
    }
}

void TopBarComponent::paint_logo(juce::Graphics& g, juce::Rectangle<int> r) const
{
    theme::draw_frame(g, r, theme::dim(theme::green)); // framed: it opens the set menu
    auto in = r.reduced(6, 3);
    // The visible name is pun.ktu.red/3 (ADR 0239): "/3" in green after TU.RED, as on the website.
    if (layout_.width_class == BarWidth::compact) {
        // Stacked (0070 at 1280); both lines one size, as big as "TU.RED/3" fits.
        float size = 16.0f;
        const float second = text_cache::width(theme::logo_font(size), "TU.RED/3");
        if (second > static_cast<float>(in.getWidth())) {
            size *= static_cast<float>(in.getWidth()) / second;
        }
        const auto font = theme::logo_font(size);
        g.setFont(font);
        g.setColour(theme::magenta);
        text_cache::draw(g, "PUN.K", in.removeFromTop(19), juce::Justification::centredLeft, false, theme::magenta);
        const int tu = juce::roundToInt(text_cache::width(font, "TU.RED"));
        g.setColour(theme::lavender);
        text_cache::draw(g, "TU.RED", in, juce::Justification::centredLeft, false, theme::lavender);
        g.setColour(theme::green);
        text_cache::draw(g, "/3", in.withTrimmedLeft(tu), juce::Justification::centredLeft, false, theme::green);
        return;
    }
    auto top = in.removeFromTop(24);
    // As big as fits (OCR A is monospaced and wide, ADR 0242).
    float size = layout_.width_class == BarWidth::medium ? 17.0f : 20.0f;
    const float whole = text_cache::width(theme::logo_font(size), "PUN.KTU.RED/3");
    if (whole > static_cast<float>(top.getWidth())) {
        size *= 0.92f * static_cast<float>(top.getWidth()) / whole;
    }
    const auto font = theme::logo_font(size);
    g.setFont(font);
    const int w = juce::roundToInt(text_cache::width(font, "PUN.K"));
    const int tu = juce::roundToInt(text_cache::width(font, "TU.RED"));
    const int baseline = top.getY() + juce::roundToInt(static_cast<float>(top.getHeight()) * 0.5f + font.getAscent() * 0.4f);
    g.setColour(theme::magenta);
    text_cache::draw_line(g, "PUN.K", font, juce::Point<int>(top.getX(), baseline).toFloat(), theme::magenta); // never truncated
    g.setColour(theme::lavender);
    text_cache::draw_line(g, "TU.RED", font, juce::Point<int>(top.getX() + w, baseline).toFloat(), theme::lavender);
    g.setColour(theme::green);
    text_cache::draw_line(g, "/3", font, juce::Point<int>(top.getX() + w + tu, baseline).toFloat(), theme::green);
    // The set's name (issue #140), with a dot while unsaved.
    auto name = in;
    text(g, set_name_, name.removeFromLeft(name.getWidth() - 12), theme::dim(theme::lavender), 11.0f);
    if (set_dirty_) {
        g.setColour(theme::lavender);
        g.fillEllipse(name.withSizeKeepingCentre(6, 6).toFloat());
    }
}

void TopBarComponent::paint_view(juce::Graphics& g, juce::Rectangle<int> r, BarPart part, bool down) const
{
    const bool compact = layout_.width_class == BarWidth::compact;
    const bool medium = layout_.width_class == BarWidth::medium;
    if (compact) {
        // One toggle (0070 at 1280): shows the view, a tap switches.
        const juce::String name = view_ == ui::View::instrument ? "INST" : "SCN";
        paint_word(g, r, name, false, down, theme::green);
        text(g, "TAB", r.reduced(4, 2).removeFromBottom(11), theme::dim(theme::green), 10.0f,
             juce::Justification::centredRight);
        return;
    }
    const bool instrument = part == BarPart::view_a;
    const bool selected = (view_ == ui::View::instrument) == instrument;
    const juce::String name = instrument ? (medium ? "INST" : "INSTRUMENT") : (medium ? "SCN" : "SCENES");
    paint_word(g, r, name, selected, down, theme::green);
}

void TopBarComponent::paint_play(juce::Graphics& g, juce::Rectangle<int> r, bool down) const
{
    const auto& tr = model_.state().transport;
    if (tr.armed) {
        // ARMED (0021): 40% fill blinking hard on the beat; the word steady.
        theme::draw_frame(g, r, theme::green);
        if (blink_on(now_ms_)) {
            g.setColour(theme::green.withAlpha(0.4f));
            g.fillRect(r.reduced(1));
        }
        text(g, "PLAY", r.reduced(4, 2), theme::green, 18.0f, juce::Justification::centred);
        return;
    }
    paint_word(g, r, "PLAY", tr.playing, down, theme::green);
}

void TopBarComponent::paint_position(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const auto& s = model_.state();
    const auto& tr = s.transport;
    auto in = r.reduced(4, 3);
    const juce::String state = tr.armed ? "ARMED" : tr.playing ? "PLAYING" : "STOPPED";
    const juce::Colour ink = tr.playing || tr.armed ? theme::green : theme::dim(theme::green);
    text(g, state, in.removeFromTop(13), ink, 11.0f);
    // Four beat squares: the beat ticking (also while stopped), or, armed,
    // the countdown to the start, steady.
    constexpr int sq = 9;
    constexpr int gap = 3;
    auto squares = in.removeFromRight(4 * sq + 3 * gap);
    const std::uint32_t bpb = std::max<std::uint32_t>(1, tr.beats_per_bar);
    std::uint32_t lit_from = tr.beat % 4;
    std::uint32_t lit_count = 1;
    if (tr.armed) {
        const std::uint32_t left = s.click.count_in_left > 0 ? s.click.count_in_left : bpb - std::min(tr.beat, bpb - 1);
        lit_from = 0;
        lit_count = std::min<std::uint32_t>(4, left);
    }
    const int y = squares.getCentreY() - sq / 2;
    for (std::uint32_t i = 0; i < 4; ++i) {
        const juce::Rectangle<int> box(squares.getX() + static_cast<int>(i) * (sq + gap), y, sq, sq);
        const bool lit = i >= lit_from && i < lit_from + lit_count;
        g.setColour(i < bpb ? theme::green : theme::dim(theme::green));
        if (lit) {
            g.fillRect(box);
        } else {
            g.drawRect(box, 1);
        }
    }
    // The song position (0125): counts from 001.1 on PLAY, STOP holds it.
    const auto song = ui::song_position(tr);
    const auto readout = [](ui::SongPosition p) {
        return padded(static_cast<int>(p.bar) + 1, 3) + "." + juce::String(static_cast<int>(p.beat) + 1);
    };
    text(g, readout(song), in.withTrimmedRight(4), ink, 21.0f);
    if (const auto next = ui::song_position_next(tr)) {
        // The next beat's readout, made ahead (issue #150).
        text_cache::prepare_fitted(g, readout(*next), in.withTrimmedRight(4), juce::Justification::centredLeft, 1, 0.75f,
                                   ink);
    }
}

void TopBarComponent::paint_tempo(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const auto& tr = model_.state().transport;
    auto in = r.reduced(5, 3);
    if (typing_.active()) {
        g.setColour(theme::green);
        g.drawRect(r, 3);
        text(g, "ENTER / ESC", in.removeFromTop(13), theme::lavender, 10.0f);
        const juce::String typed = str(typing_.text());
        text(g, typed + "_", in, typing_.fresh() ? theme::dim(theme::green) : theme::green, 20.0f);
        return;
    }
    // SYNC folds into the tempo label (0070 at 1366; below 2560 with the meter tile, ADR 0323).
    const auto look = ui::tempo_look(tr, layout_.width_class < BarWidth::wide && !fullscreen_);
    const bool ramp = look.kind == ui::TempoTile::ramp;
    if (look.kind == ui::TempoTile::pending) {
        // ON NEXT BEAT (0061, 0070): dashed until the grid takes it.
        g.setColour(theme::green);
        dashed_rect(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
    } else if (fullscreen_) {
        // Read-only in the full-screen strip: unframed.
    } else {
        theme::draw_frame(g, r, ramp ? theme::lavender : theme::green);
    }
    auto line = in.removeFromTop(13);
    if (ramp) {
        // A scene's RAMP (issue #340): a slope up or down, and where it ends.
        const auto s = line.removeFromLeft(12).toFloat().withSizeKeepingCentre(9.0f, 8.0f);
        juce::Path slope;
        slope.addTriangle(s.getX(), s.getBottom(), s.getRight(), s.getBottom(), look.rising ? s.getRight() : s.getX(), s.getY());
        g.setColour(theme::lavender);
        g.fillPath(slope);
    }
    text(g, str(look.label), line, look.kind == ui::TempoTile::own ? theme::dim(theme::green) : theme::lavender, ramp ? 12.0f : look.kind == ui::TempoTile::scene ? 11.0f : 10.0f);
    text(g, str(look.value).paddedLeft(' ', 6), in, theme::green, 20.0f);
}

void TopBarComponent::paint_meter(juce::Graphics& g, juce::Rectangle<int> r) const
{
    // The set's meter (ADR 0323), as the tempo: framed; a new one dashed and
    // NEXT BAR until the grid's bar line takes it.
    const auto& tr = model_.state().transport;
    auto in = r.reduced(5, 3);
    const bool pending = tr.meter_pending();
    g.setColour(theme::green);
    if (pending) {
        dashed_rect(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
    } else {
        theme::draw_frame(g, r, theme::green);
    }
    text(g, pending ? "NEXT BAR" : "METER", in.removeFromTop(13), pending ? theme::lavender : theme::dim(theme::green), 10.0f);
    text(g, str(ui::meter_tile_text(tr)), in, theme::green, 20.0f);
}

void TopBarComponent::paint_launch_q(juce::Graphics& g, juce::Rectangle<int> r, bool down) const
{
    // The set's launch quantize (ADR 0404), as the meter: Q over BAR, BEAT or NOW.
    const auto value = str(ui::launch_q_text(model_.state().transport.launch_quantize));
    if (down) {
        g.setColour(theme::green);
        g.fillRect(r);
    } else {
        theme::draw_frame(g, r, theme::green);
    }
    auto in = r.reduced(5, 3);
    text(g, "Q", in.removeFromTop(13), down ? theme::background : theme::dim(theme::green), 10.0f);
    text(g, value, in, down ? theme::background : theme::green, 20.0f);
}

void TopBarComponent::paint_message(juce::Graphics& g, juce::Rectangle<int> r) const
{
    if (learn_.on()) {
        // The learn strip (0070): what to do, FORGET, DONE.
        theme::draw_frame(g, r, theme::lavender);
        auto in = r;
        auto done = in.removeFromRight(done_zone);
        g.setColour(theme::lavender);
        g.fillRect(done.reduced(2));
        text(g, "DONE", done.reduced(4), theme::background, 16.0f, juce::Justification::centred);
        const auto& target = learn_.target();
        const bool mapped = !target.empty() && mapping_ != nullptr && ui::learned_tag(*mapping_, target).has_value();
        if (mapped) {
            auto forget = in.removeFromRight(forget_zone).reduced(2);
            theme::draw_frame(g, forget, theme::lavender);
            text(g, "FORGET", forget.reduced(4), theme::lavender, 14.0f, juce::Justification::centred);
        }
        if (learn_note_shown()) {
            // WHAT'S MAPPED? and the notes-taken warning (ADR 0206): the line
            // and its FORGET / UNDO.
            if (note_button_.isNotEmpty()) {
                auto button = in.removeFromRight(forget_zone).reduced(2);
                g.setColour(theme::lavender);
                g.fillRect(button);
                text(g, note_button_, button.reduced(4), theme::background, 14.0f, juce::Justification::centred);
            }
            auto body = in.reduced(8, 3);
            text(g, note_heading_.isEmpty() ? juce::String("MIDI LEARN") : "MIDI LEARN  " + note_heading_,
                 body.removeFromTop(13), theme::lavender, 10.0f);
            text(g, note_text_, body, theme::lavender, 15.0f);
            return;
        }
        auto body = in.reduced(8, 3);
        text(g, "MIDI LEARN", body.removeFromTop(13), theme::lavender, 10.0f);
        const juce::String line = target.empty() ? juce::String("TAP A PART, OR MOVE A CONTROL: WHAT'S MAPPED?")
                                                 : str(ui::app_action_words(target).text) + ": MOVE A MIDI CONTROL";
        text(g, line, body, theme::lavender, 15.0f);
        return;
    }
    if (offer_shown_) {
        // The recovery offer (issue #142): a lavender strip, DISCARD at the
        // right, RECOVER (filled) before it; a newer message takes the line.
        theme::draw_frame(g, r, theme::lavender);
        const auto discard = offer_button(false);
        auto d = juce::Rectangle<int>(r.getX() + discard.getStart(), r.getY(), discard.getLength(), r.getHeight());
        theme::draw_frame(g, d.reduced(2), theme::lavender);
        text(g, "DISCARD", d.reduced(4), theme::lavender, 15.0f, juce::Justification::centred);
        int right = d.getX();
        if (offer_can_recover_) {
            const auto recover = offer_button(true);
            auto rr = juce::Rectangle<int>(r.getX() + recover.getStart(), r.getY(), recover.getLength(), r.getHeight());
            g.setColour(theme::lavender);
            g.fillRect(rr.reduced(2));
            text(g, "RECOVER", rr.reduced(4), theme::background, 15.0f, juce::Justification::centred);
            right = rr.getX();
        }
        auto body = r.withRight(right).reduced(8, 3);
        const bool newer = message_.shown() && message_.serial() != offer_serial_;
        if (newer) {
            const bool failure = message_.kind() == ui::MessageKind::failure;
            text(g, str(message_.text()), body, failure ? theme::alarm : theme::lavender, 15.0f);
        } else {
            text(g, "LAST SESSION DIDN'T END CLEANLY", body.removeFromTop(13), theme::dim(theme::lavender), 10.0f);
            text(g, offer_text_, body, theme::lavender, 15.0f);
        }
        return;
    }
    if (!message_.shown()) {
        return;
    }
    const bool failure = message_.kind() == ui::MessageKind::failure;
    auto in = r.reduced(6, 0);
    if (const auto action = message_action(); action.isNotEmpty()) {
        // A message's button at the right (issue #160: OPEN FOLDER).
        const auto zone = message_action_button();
        const auto b = juce::Rectangle<int>(r.getX() + zone.getStart(), r.getY(), zone.getLength(), r.getHeight());
        theme::draw_frame(g, b.reduced(2), theme::lavender);
        text(g, action, b.reduced(6), theme::lavender, 15.0f, juce::Justification::centred);
        in.setRight(b.getX() - 2);
    }
    auto square = in.removeFromLeft(12);
    g.setColour(failure ? theme::alarm : theme::lavender);
    g.fillRect(square.withSizeKeepingCentre(10, 10));
    in.removeFromLeft(6);
    // Two lines when one doesn't hold it (issue #295: 1920's slot is narrower
    // than ONE SIDE SILENT: PLAYING L ON BOTH).
    g.setFont(theme::font(15.0f));
    text_cache::draw_fitted(g, str(message_.text()), in, juce::Justification::centredLeft, 2, 0.75f,
                            failure ? theme::alarm : theme::lavender);
}

void TopBarComponent::paint_keys(juce::Graphics& g, juce::Rectangle<int> r) const
{
    // What the instrument receives now (0071): computer keys filled, MIDI
    // outlined; the octave and (from 1920) the velocity.
    auto in = r.reduced(4, 3);
    juce::String head = "KEYS  OCT " + juce::String(keys_.octave >= 0 ? "+" : "") + juce::String(keys_.octave);
    if (layout_.width_class >= BarWidth::full) {
        head << "  VEL " << (keys_.velocity > 0 ? padded(keys_.velocity, 3) : juce::String("---"));
    }
    text(g, head, in.removeFromTop(13), theme::dim(theme::green), 10.0f);
    in.removeFromTop(2);
    constexpr int chip_w = 30;
    constexpr int chip_gap = 3;
    const int fits = std::max(1, (in.getWidth() + chip_gap) / (chip_w + chip_gap));
    if (keys_.chips.empty()) {
        text(g, "-", in, theme::dim(theme::green), 14.0f);
        return;
    }
    const int n = static_cast<int>(keys_.chips.size());
    const int shown = n > fits ? fits - 1 : n;
    for (int i = 0; i < shown; ++i) {
        const auto& chip = keys_.chips[static_cast<std::size_t>(i)];
        const juce::Rectangle<int> box(in.getX() + i * (chip_w + chip_gap), in.getY(), chip_w, in.getHeight());
        const juce::String name = str(ui::note_name(chip.note));
        if (chip.computer) {
            g.setColour(theme::green);
            g.fillRect(box);
            text(g, name, box.reduced(2, 0), theme::background, 12.0f, juce::Justification::centred);
        } else {
            theme::draw_frame(g, box, theme::green);
            text(g, name, box.reduced(2, 0), theme::green, 12.0f, juce::Justification::centred);
        }
    }
    if (shown < n) {
        const juce::Rectangle<int> more(in.getX() + shown * (chip_w + chip_gap), in.getY(), chip_w, in.getHeight());
        text(g, "+" + juce::String(n - shown), more, theme::green, 12.0f, juce::Justification::centred);
    }
}

void TopBarComponent::paint_master(juce::Graphics& g, juce::Rectangle<int> r) const
{
    // MAIN after the limiter, in master grey; the peak readout; the CLIP
    // latch (red only above 0 dB, lit until tapped). A tap opens MASTER.
    const auto& m = model_.state().master;
    theme::draw_frame(g, r, theme::master);
    auto in = r.reduced(1);
    auto clip = in.removeFromRight(clip_zone);
    if (m.clip) {
        g.setColour(theme::alarm);
        g.fillRect(clip);
        text(g, "CLIP", clip.reduced(2), theme::background, 13.0f, juce::Justification::centred);
    } else {
        g.setColour(theme::dim(theme::master));
        g.fillRect(clip.removeFromLeft(1));
        text(g, "CLIP", clip.reduced(2), theme::dim(theme::master), 13.0f, juce::Justification::centred);
    }
    auto body = in.reduced(5, 2);
    auto head = body.removeFromTop(14);
    text(g, db_text(peak_hold_), head.removeFromRight(40), theme::master, 11.0f, juce::Justification::centredRight);
    text(g, "MAIN", head, theme::dim(theme::master), 10.0f);
    body.removeFromTop(3);
    for (std::size_t c = 0; c < 2; ++c) {
        auto bar = body.removeFromTop(8);
        body.removeFromTop(3);
        g.setColour(theme::dim(theme::master));
        g.drawRect(bar, 1);
        const int w = juce::roundToInt(meter_normal(m.peak[c]) * static_cast<float>(bar.getWidth()));
        g.setColour(theme::master);
        g.fillRect(bar.withWidth(w));
    }
}

void TopBarComponent::paint_cpu(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const auto& cpu = model_.state().cpu;
    const int percent = std::min(999, juce::roundToInt(cpu.worst * 100.0f));
    const bool wide = layout_.width_class >= BarWidth::full;
    auto in = r.reduced(5, 3);
    switch (cpu.monitor.level()) {
    case ui::CpuLevel::alarm: {
        // Red, counting dropouts, latched until tapped.
        g.setColour(theme::alarm);
        g.fillRect(r);
        const auto drops = cpu.monitor.alarm_dropouts();
        text(g, "ALARM", in.removeFromTop(16), theme::background, 15.0f);
        text(g, drops > 0 ? juce::String(static_cast<juce::int64>(drops)) + (wide ? " DROPOUTS" : " DROP")
                          : padded(percent, 3) + "%",
             in, theme::background, 12.0f);
        return;
    }
    case ui::CpuLevel::high:
        // Inverted green with the word HIGH, not red.
        g.setColour(theme::green);
        g.fillRect(r);
        text(g, "HIGH", in.removeFromTop(14), theme::background, 11.0f);
        text(g, "CPU " + padded(percent, 3) + "%", in, theme::background, 15.0f);
        return;
    case ui::CpuLevel::ok: break;
    }
    theme::draw_frame(g, r, theme::green);
    auto head = in.removeFromTop(14);
    text(g, "CPU", head, theme::dim(theme::green), 10.0f);
    if (wide) {
        // Voices drop below 1920.
        text(g, "V " + padded(static_cast<int>(cpu.voices), 3), head, theme::dim(theme::green), 10.0f,
             juce::Justification::centredRight);
    }
    text(g, padded(percent, 3) + "%", in, theme::green, 18.0f);
}

void TopBarComponent::paint_cpu_history(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const auto& mon = model_.state().cpu.monitor;
    auto in = r.reduced(2, 3);
    text(g, "CPU 60 S", in.removeFromTop(12), theme::dim(theme::green), 9.0f);
    g.setColour(theme::dim(theme::green));
    g.drawHorizontalLine(in.getBottom() - 1, static_cast<float>(in.getX()), static_cast<float>(in.getRight()));
    const float step = static_cast<float>(in.getWidth()) / static_cast<float>(ui::CpuMonitor::history_seconds);
    for (std::size_t ago = 0; ago < mon.history_size(); ++ago) {
        const float v = std::clamp(mon.history(ago), 0.0f, 1.0f);
        const float x = static_cast<float>(in.getRight()) - step * static_cast<float>(ago + 1);
        const float h = v * static_cast<float>(in.getHeight());
        g.setColour(v >= ui::cpu_alarm ? theme::alarm : v >= ui::cpu_high ? theme::green : theme::dim(theme::green));
        g.fillRect(juce::Rectangle<float>(x, static_cast<float>(in.getBottom()) - h, std::max(1.0f, step - 0.4f), h));
    }
}

void TopBarComponent::paint_time(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const bool playing = model_.state().transport.playing;
    auto in = r.reduced(5, 3);
    auto head = in.removeFromTop(13);
    text(g, "TIME", head, theme::dim(theme::green), 10.0f);
    text(g, juce::Time::getCurrentTime().formatted("%H:%M"), head, theme::lavender, 11.0f,
         juce::Justification::centredRight);
    text(g, clock_text(elapsed_ms_), in, playing ? theme::green : theme::dim(theme::green), 20.0f);
}

void TopBarComponent::paint_scene(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const auto& sc = model_.state().scene;
    auto in = r.reduced(5, 3);
    text(g, "SCENE  NOW > NEXT", in.removeFromTop(13), theme::dim(theme::green), 10.0f);
    const juce::String now = sc.playing != 0 ? padded(static_cast<int>(sc.playing), 2) : juce::String("--");
    juce::String next = "--";
    if (sc.launch_pending) {
        next = sc.stop_all_pending ? juce::String("STOP") : padded(static_cast<int>(sc.pending), 2);
    } // else nothing waits: the scene loops (the chain's next step: #145+)
    text(g, now + " > " + next, in, sc.playing != 0 ? theme::green : theme::dim(theme::green), 20.0f);
}

void TopBarComponent::paint_alert(juce::Graphics& g, juce::Rectangle<int> r) const
{
    g.setColour(theme::alarm);
    g.fillRect(r);
    text(g, alert_text(), r.reduced(6, 2), theme::background, 15.0f, juce::Justification::centred);
}

void TopBarComponent::paint_learn(juce::Graphics& g, juce::Rectangle<int> r, BarPart part) const
{
    // MIDI learn (0070): the tag on each mappable part; unmapped: a dashed
    // + LEARN. The part waiting for a control: a 3 px lavender frame.
    const auto action = action_of(part);
    if (!learn_.on() || action.empty()) {
        return;
    }
    if (learn_.marked(action)) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    std::optional<std::string> tag;
    if (mapping_ != nullptr) {
        tag = ui::learned_tag(*mapping_, action);
    }
    const juce::String label = tag ? str(*tag) : juce::String("+ LEARN");
    const auto font = theme::font(10.0f);
    const int w = std::min(r.getWidth(), juce::roundToInt(text_cache::width(font, label)) + 6);
    const juce::Rectangle<int> box(r.getRight() - w, 0, w, 13);
    g.setFont(font);
    if (tag) {
        g.setColour(theme::lavender);
        g.fillRect(box);
        g.setColour(theme::background);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        dashed_rect(g, box.toFloat().reduced(0.5f), 2.0f, 2.0f);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false, tag ? theme::background : theme::lavender);
}

} // namespace pun::app
