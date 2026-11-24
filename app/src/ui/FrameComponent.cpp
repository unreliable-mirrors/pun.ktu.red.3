#include "FrameComponent.h"

#include "Theme.h"

#include <pun/platform/mapping_file.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

void place(juce::Component& c, const ui::Rect& r)
{
    c.setBounds(to_juce(r));
    c.setVisible(!r.empty());
}

juce::String note_name(int note)
{
    static const char* const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return juce::String(names[note % 12]) + juce::String(note / 12 - 2); // 60 = C3
}

// Fixed-width readouts (0019: values never jump in width).
juce::String padded(int value, int digits)
{
    return juce::String(value).paddedLeft('0', digits);
}

juce::String db(float peak)
{
    if (peak <= 0.0f) {
        return " -INF";
    }
    return juce::String(20.0f * std::log10(peak), 1).paddedLeft(' ', 5);
}

const std::array<int, ui::tab_count> tab_keys{juce::KeyPress::F1Key, juce::KeyPress::F2Key, juce::KeyPress::F3Key,
                                                   juce::KeyPress::F4Key};

double now_ms()
{
    return juce::Time::getMillisecondCounterHiRes();
}

} // namespace

// ---------------------------------------------------------------------------

BlockPlaceholder::BlockPlaceholder(juce::String name, juce::Colour colour, bool dim)
    : title_(std::move(name)), colour_(colour), dim_(dim)
{
    setOpaque(true);
    setInterceptsMouseClicks(false, false);
}

void BlockPlaceholder::set_title(const juce::String& title)
{
    if (title != title_) {
        title_ = title;
        repaint();
    }
}

void BlockPlaceholder::set_detail(const juce::String& detail)
{
    if (detail != detail_) {
        detail_ = detail;
        repaint();
    }
}

void BlockPlaceholder::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const juce::Colour c = dim_ ? theme::dim(colour_) : colour_;
    theme::draw_frame(g, getLocalBounds(), c);
    auto area = getLocalBounds().reduced(10, 6);
    g.setColour(c);
    g.setFont(theme::font(18.0f));
    g.drawText(title_, area.removeFromTop(24), juce::Justification::topLeft, true);
    if (detail_.isNotEmpty()) {
        g.setColour(dim_ ? theme::dim(theme::lavender) : theme::lavender);
        g.setFont(theme::font(14.0f));
        g.drawText(detail_, area.removeFromTop(20), juce::Justification::topLeft, true);
    }
}

// ---------------------------------------------------------------------------

void SwitcherTiles::set(const Look& look)
{
    if (!(look == look_)) {
        look_ = look;
        repaint();
    }
}

void SwitcherTiles::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    for (std::size_t i = 0; i < ui::tab_count; ++i) {
        const auto tile = look_.tiles[i];
        const bool shown = static_cast<std::size_t>(look_.shown) == i;
        const bool latched = static_cast<std::size_t>(look_.latched) == i;
        const juce::String key = "F" + juce::String(static_cast<int>(i) + 1);
        if (shown && !look_.peeking) {
            g.setColour(theme::green);
            g.fillRect(tile);
            g.setColour(theme::background); // text on a solid fill
        } else if (shown) {
            // A peek: dashed frame, not latched.
            g.setColour(theme::green);
            const float dashes[] = {4.0f, 3.0f};
            const auto r = tile.toFloat().reduced(0.5f);
            for (const auto& line : {juce::Line<float>(r.getTopLeft(), r.getTopRight()),
                                     juce::Line<float>(r.getTopRight(), r.getBottomRight()),
                                     juce::Line<float>(r.getBottomRight(), r.getBottomLeft()),
                                     juce::Line<float>(r.getBottomLeft(), r.getTopLeft())}) {
                g.drawDashedLine(line, dashes, 2, 1.0f);
            }
        } else {
            theme::draw_frame(g, tile, latched ? theme::green : theme::dim(theme::green));
            g.setColour(latched ? theme::green : theme::dim(theme::green));
        }
        auto text = tile.reduced(6, 4);
        if (look_.folded) {
            g.setFont(theme::font(14.0f));
            g.drawText(key, text, juce::Justification::centred, false);
        } else {
            g.setFont(theme::font(13.0f));
            g.drawText(key, text.removeFromTop(16), juce::Justification::topLeft, false);
            g.setFont(theme::font(15.0f));
            g.drawFittedText(look_.names[i], text, juce::Justification::topLeft, 2);
        }
    }
}

// ---------------------------------------------------------------------------

struct FrameComponent::Measure {
    double seconds = 5.0;
    std::function<void(const juce::String&)> report;
    int phase = 0; // 0: repaint on change, 1: full repaint every frame
    double start_ms = 0.0;
    std::uint64_t frames0 = 0;
    std::uint64_t cycles0 = 0;
    std::uint64_t tsc0 = 0;
    std::uint64_t paints0 = 0;
    double paint_total0 = 0.0;
    std::uint64_t ticks = 0;
    double tick_total_ms = 0.0;
    double tick_max_ms = 0.0;
};

namespace {

std::uint64_t thread_cycles(void* thread)
{
    ULONG64 cycles = 0;
    if (thread != nullptr) {
        (void)QueryThreadCycleTime(static_cast<HANDLE>(thread), &cycles);
    }
    return cycles;
}

} // namespace

FrameComponent::FrameComponent(ui::ViewModel& model, Options options)
    : model_(model),
      options_(options),
      top_bar_(model),
      fullscreen_visuals_("VISUALS (FULL SCREEN)", theme::lavender, true),
      left_visuals_("VISUALS IN", theme::lavender, true),
      right_visuals_("VISUALS OUT", theme::lavender, true),
      tracks_row_("TRACKS", theme::green),
      midi_fx_row_("MIDI FX", theme::green),
      sound_("SOUND", theme::green),
      stop_row_("STOP ROW", theme::green),
      scene_grid_("SCENE GRID", theme::green),
      bottom_content_("CONTEXT", theme::green)
{
    setOpaque(true);
    setWantsKeyboardFocus(true);
    for (auto* c : std::initializer_list<juce::Component*>{&top_bar_, &fullscreen_visuals_, &left_visuals_, &right_visuals_, &tracks_row_,
                                                          &midi_fx_row_, &sound_, &stop_row_, &scene_grid_,
                                                          &bottom_content_, &switcher_tiles_}) {
        addAndMakeVisible(*c);
    }
    switcher_tiles_.setOpaque(true);
    sound_.set_detail("SOUND IN / SHAPE");
    fullscreen_visuals_.set_detail("F11, ESC OR VIS GOES BACK");
    top_bar_.on_toggle_view = [this] { toggle_view(); };
    top_bar_.on_toggle_visuals = [this] { toggle_fullscreen(); };
    top_bar_.on_open_master = [this] {
        const double now = now_ms();
        switcher_.press(ui::Tab::master, now); // a tap latches MASTER (F4)
        switcher_.release(ui::Tab::master, now);
        update_blocks(~0u, now);
    };
    top_bar_.on_open_settings = [this] {
        if (on_open_settings) {
            on_open_settings();
        }
    };
    top_bar_.on_open_utility = [this] {
        if (on_open_utility) {
            on_open_utility();
        }
    };
    top_bar_.return_focus = [this] { grabKeyboardFocus(); };
    top_bar_.on_forget = [this](const std::string& app) {
        if (inputs_ != nullptr) {
            apply_mapping(ui::forget_binding(inputs_->mapper().mapping(), app),
                          "FORGOT " + juce::String(app).toUpperCase().replace("_", " "));
        }
    };
    top_bar_.set_view(options_.view);
    top_bar_.set_fullscreen(options_.fullscreen);
    if (options_.learn) {
        top_bar_.set_learn(true);
    }
    situation_ = situation();

    if (options_.opengl) {
        gl_.setRenderer(this);
        gl_.setComponentPaintingEnabled(true);
        gl_.setContinuousRepainting(false);
        gl_.setSwapInterval(1);
        gl_.attachTo(*this);
    }
    vblank_ = std::make_unique<juce::VBlankAttachment>(this, [this] { tick(); });
    startTimerHz(10);
}

FrameComponent::~FrameComponent()
{
    stopTimer();
    vblank_.reset();
    if (options_.opengl) {
        gl_.detach();
    }
    if (void* thread = gl_thread_.exchange(nullptr)) {
        CloseHandle(static_cast<HANDLE>(thread));
    }
}

void FrameComponent::newOpenGLContextCreated()
{
    HANDLE handle = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle,
                        THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0)) {
        if (void* old = gl_thread_.exchange(handle)) {
            CloseHandle(static_cast<HANDLE>(old));
        }
    }
}

void FrameComponent::renderOpenGL()
{
    frames_.fetch_add(1, std::memory_order_relaxed);
    paint_start_ms_ = now_ms(); // the components paint next, on this thread (paintOverChildren ends it)
}

ui::Situation FrameComponent::situation() const
{
    const auto& s = model_.state();
    ui::Situation now;
    now.view = options_.view;
    now.track = s.selected;
    if (s.selected < ui::max_tracks) {
        const auto& t = s.tracks[s.selected];
        now.has_sound = t.has_sound;
        now.recording = t.rec_armed || t.recording;
    }
    return now;
}

void FrameComponent::resized()
{
    apply_layout();
}

void FrameComponent::apply_layout()
{
    ui::FrameOptions o;
    o.width = getWidth();
    o.height = getHeight();
    o.visuals = options_.visuals;
    o.view = options_.view;
    o.bottom = options_.bottom;
    layout_ = ui::layout_frame(o);

    place(top_bar_, layout_.top_bar);
    if (options_.fullscreen) {
        // Full-screen visuals (0070, 0076): the visuals and the bar's strip.
        for (auto* c : std::initializer_list<juce::Component*>{&left_visuals_, &right_visuals_, &tracks_row_,
                                                              &midi_fx_row_, &sound_, &stop_row_, &scene_grid_,
                                                              &bottom_content_, &switcher_tiles_}) {
            c->setVisible(false);
        }
        place(fullscreen_visuals_, {0, layout_.top_bar.h, o.width, o.height - layout_.top_bar.h});
    } else {
        fullscreen_visuals_.setVisible(false);
        place(left_visuals_, layout_.left_visuals);
        place(right_visuals_, layout_.right_visuals);
        place(tracks_row_, layout_.tracks_row);
        place(midi_fx_row_, layout_.midi_fx_row);
        place(sound_, layout_.sound);
        place(stop_row_, layout_.stop_row);
        place(scene_grid_, layout_.scene_grid);
        place(bottom_content_, layout_.bottom_content);
        place(switcher_tiles_, layout_.switcher);
    }
    update_blocks(~0u, now_ms());
}

void FrameComponent::paint(juce::Graphics& g)
{
    if (!options_.opengl) {
        paint_start_ms_ = now_ms(); // with OpenGL: renderOpenGL(), before the components paint
    }
    g.fillAll(theme::background); // under the blocks (the frame has no gutters, 0048 as amended)
}

void FrameComponent::paintOverChildren(juce::Graphics&)
{
    const double ms = now_ms() - paint_start_ms_;
    paints_.fetch_add(1, std::memory_order_relaxed);
    paint_ms_total_.store(paint_ms_total_.load(std::memory_order_relaxed) + ms, std::memory_order_relaxed);
    if (ms > paint_ms_max_.load(std::memory_order_relaxed)) {
        paint_ms_max_.store(ms, std::memory_order_relaxed);
    }
    if (!painted_) {
        painted_ = true;
        if (on_first_paint) {
            juce::MessageManager::callAsync([safe = juce::Component::SafePointer<FrameComponent>(this)] {
                if (safe != nullptr && safe->on_first_paint) {
                    safe->on_first_paint();
                }
            });
        }
    }
}

bool FrameComponent::keyPressed(const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    if (mods.isCtrlDown() || mods.isAltDown() || mods.isCommandDown()) {
        return top_bar_.key_pressed(key); // Ctrl+L learn, Ctrl+S
    }
    for (std::size_t i = 0; i < tab_keys.size(); ++i) {
        if (key.getKeyCode() == tab_keys[i]) {
            switcher_.press(static_cast<ui::Tab>(i), now_ms());
            update_blocks(~0u, now_ms());
            return true;
        }
    }
    if (key.getKeyCode() == juce::KeyPress::tabKey && !mods.isShiftDown()) {
        top_bar_.perform(ui::bar_action::view, true, now_ms());
        return true;
    }
    // The bar's keys (SPACE, \, F11, - / +, Esc in learn or full-screen);
    // the rest are the instrument keys: the keyboard source on the window.
    return top_bar_.key_pressed(key);
}

bool FrameComponent::keyStateChanged(bool)
{
    check_tab_release(now_ms());
    top_bar_.key_state_changed();
    return false; // the keyboard source sees every key change too
}

void FrameComponent::check_tab_release(double now)
{
    if (const auto held = switcher_.held()) {
        if (!juce::KeyPress::isKeyCurrentlyDown(tab_keys[static_cast<std::size_t>(*held)])) {
            switcher_.release(*held, now);
            update_blocks(~0u, now);
        }
    }
}

void FrameComponent::timerCallback()
{
    if (now_ms() - last_tick_ms_ >= 100.0) {
        tick();
    }
}

void FrameComponent::tick()
{
    const double start = now_ms();
    last_tick_ms_ = start;
    const auto dirty = model_.update(start);
    if (on_tick) {
        on_tick(start);
    }
    check_tab_release(start);
    if (inputs_ != nullptr) {
        top_bar_.set_keys(ui::keys_view(inputs_->mapper())); // KEYS (0071)
    }
    top_bar_.tick(dirty, start);
    update_blocks(dirty, start);
    if (force_full_repaint_) {
        repaint();
    }

    if (measure_ == nullptr) {
        return;
    }
    auto& m = *measure_;
    const double end = now_ms();
    ++m.ticks;
    m.tick_total_ms += end - start;
    m.tick_max_ms = std::max(m.tick_max_ms, end - start);
    if (end - m.start_ms < m.seconds * 1000.0) {
        return;
    }
    const double wall_ms = end - m.start_ms;
    const auto frames = frames_.load(std::memory_order_relaxed) - m.frames0;
    const auto cycles = thread_cycles(gl_thread_.load()) - m.cycles0;
    const double cycles_per_ms = static_cast<double>(__rdtsc() - m.tsc0) / wall_ms;
    const double gl_ms = static_cast<double>(cycles) / cycles_per_ms;
    const auto paints = paints_.load(std::memory_order_relaxed) - m.paints0;
    const double paint_total = paint_ms_total_.load(std::memory_order_relaxed) - m.paint_total0;
    const double per_frame = frames > 0 ? gl_ms / static_cast<double>(frames) : 0.0;
    const double tick_mean = m.tick_total_ms / static_cast<double>(m.ticks);
    juce::String line;
    line << "frame timing (" << (m.phase == 0 ? "repaint on change" : "full repaint every frame") << ", "
         << getWidth() << "x" << getHeight() << ", " << (options_.opengl ? "OpenGL" : "software") << "): "
         << static_cast<juce::int64>(m.ticks) << " vblanks in " << juce::String(wall_ms / 1000.0, 2) << " s ("
         << juce::String(static_cast<double>(m.ticks) * 1000.0 / wall_ms, 1) << " Hz), "
         << static_cast<juce::int64>(frames) << " frames rendered; GL thread CPU " << juce::String(per_frame, 3)
         << " ms per rendered frame; paint " << static_cast<juce::int64>(paints) << "x mean "
         << juce::String(paints > 0 ? paint_total / static_cast<double>(paints) : 0.0, 3) << " ms max "
         << juce::String(paint_ms_max_.load(std::memory_order_relaxed), 3) << " ms; tick (view model) mean "
         << juce::String(tick_mean, 3) << " ms max " << juce::String(m.tick_max_ms, 3)
         << " ms; CPU per frame (GL thread + tick) " << juce::String(per_frame + tick_mean, 3) << " ms";
    if (m.report) {
        m.report(line);
    }
    if (m.phase == 0) {
        m.phase = 1;
        force_full_repaint_ = true;
        m.ticks = 0;
        m.tick_total_ms = 0.0;
        m.tick_max_ms = 0.0;
        m.start_ms = now_ms();
        m.frames0 = frames_.load(std::memory_order_relaxed);
        m.cycles0 = thread_cycles(gl_thread_.load());
        m.tsc0 = __rdtsc();
        m.paints0 = paints_.load(std::memory_order_relaxed);
        m.paint_total0 = paint_ms_total_.load(std::memory_order_relaxed);
        paint_ms_max_.store(0.0, std::memory_order_relaxed);
    } else {
        force_full_repaint_ = false;
        measure_.reset();
    }
}

void FrameComponent::measure_frames(double seconds, std::function<void(const juce::String&)> report)
{
    measure_ = std::make_unique<Measure>();
    auto& m = *measure_;
    m.seconds = seconds;
    m.report = std::move(report);
    m.start_ms = now_ms();
    m.frames0 = frames_.load(std::memory_order_relaxed);
    m.cycles0 = thread_cycles(gl_thread_.load());
    m.tsc0 = __rdtsc();
    m.paints0 = paints_.load(std::memory_order_relaxed);
    m.paint_total0 = paint_ms_total_.load(std::memory_order_relaxed);
    paint_ms_max_.store(0.0, std::memory_order_relaxed);
}

bool FrameComponent::save_snapshot(const juce::File& file)
{
    const juce::Image image = createComponentSnapshot(getLocalBounds(), true, 1.0f);
    (void)file.getParentDirectory().createDirectory();
    (void)file.deleteFile();
    juce::FileOutputStream out(file);
    juce::PNGImageFormat png;
    return out.openedOk() && png.writeImageToStream(image, out);
}

void FrameComponent::update_blocks(std::uint32_t dirty, double now)
{
    const auto& s = model_.state();

    // CONTEXT returns by itself when the situation changes (0048).
    const auto situation_now = situation();
    if (situation_now != situation_) {
        situation_ = situation_now;
        switcher_.situation_changed();
    }

    // The switcher and the bottom row's title.
    SwitcherTiles::Look look;
    for (std::size_t i = 0; i < ui::tab_count; ++i) {
        look.names[i] = juce::String(juce::CharPointer_UTF8(ui::tab_name(static_cast<ui::Tab>(i), situation_).data()),
                                     ui::tab_name(static_cast<ui::Tab>(i), situation_).size());
        const auto& r = layout_.tabs[i];
        look.tiles[i] = juce::Rectangle<int>(r.x - layout_.switcher.x, r.y - layout_.switcher.y, r.w, r.h);
    }
    look.shown = switcher_.shown();
    look.latched = switcher_.latched();
    look.peeking = switcher_.held().has_value();
    look.folded = layout_.tabs[1].y == layout_.tabs[0].y;
    switcher_tiles_.set(look);
    const bool peek_long = switcher_.peeking(now);
    bottom_content_.set_title(look.names[static_cast<std::size_t>(look.shown)] +
                              (look.peeking ? (peek_long ? " (PEEK)" : " (TAP TO LATCH)") : juce::String()));
    bottom_content_.set_detail("BOTTOM ROW " + juce::String(static_cast<int>(options_.bottom)) +
                               " PX  F1-F4: TAP LATCHES, HOLD PEEKS");

    if (dirty == 0) {
        return;
    }

    // Live lines (placeholders: the blocks replace them).
    juce::String tracks;
    tracks << static_cast<int>(s.track_count) << " TRACKS  SELECTED T" << padded(static_cast<int>(s.selected) + 1, 2);
    if (s.selected < ui::max_tracks) {
        const auto& t = s.tracks[s.selected];
        tracks << "  " << (t.has_sound ? "SOUND" : "NO SOUND YET") << "  KEY " << note_name(t.root_note)
               << (t.key_analyzing ? " ANALYZING" : "");
        if (t.clip_playing) {
            tracks << "  CLIP STEP " << padded(t.step + 1, 2) << "/" << padded(t.steps, 2);
        }
        if (t.launch_pending) {
            tracks << (t.stop_pending ? "  STOP PENDING" : "  LAUNCH PENDING");
        }
        if (t.recording || t.rec_armed) {
            tracks << (t.recording ? "  REC" : "  REC ARMED");
        }
        tracks << "  OUT" << db(std::max(t.out_peak[0], t.out_peak[1])) << " DB";
    }
    tracks_row_.set_detail(tracks);

    juce::String scenes;
    if (s.scene.playing != 0) {
        scenes << "SCENE " << static_cast<int>(s.scene.playing) << " PLAYING  BAR " << s.scene.bar + 1 << "/"
               << s.scene.bars << "  PASS " << s.scene.pass + 1 << "/" << s.scene.repeats;
    } else {
        scenes << "NO SCENE PLAYING";
    }
    if (s.scene.launch_pending) {
        scenes << (s.scene.stop_all_pending ? "  STOP ALL PENDING" : "  SCENE " + juce::String(s.scene.pending) + " PENDING");
    }
    scene_grid_.set_detail(scenes);
    left_visuals_.set_detail("12.5%");
    right_visuals_.set_detail("12.5%");
}

} // namespace pun::app

namespace pun::app {

void FrameComponent::toggle_view()
{
    options_.view = options_.view == ui::View::instrument ? ui::View::scenes : ui::View::instrument;
    top_bar_.set_view(options_.view);
    apply_layout();
}

void FrameComponent::toggle_fullscreen()
{
    options_.fullscreen = !options_.fullscreen;
    top_bar_.set_fullscreen(options_.fullscreen);
    apply_layout();
}

void FrameComponent::post_message(const juce::String& text, ui::MessageKind kind)
{
    top_bar_.post_message(text, kind);
}

void FrameComponent::attach_inputs(platform::InputManager& inputs, juce::File mapping_file)
{
    inputs_ = &inputs;
    mapping_file_ = std::move(mapping_file);
    top_bar_.set_mapping(&inputs.mapper().mapping());
    // Learned MIDI controls drive the bar (0070: everything is mappable).
    inputs.on_app_action = [this](const engine::AppAction& a) { top_bar_.perform(a.name, a.pressed, now_ms()); };
    // MIDI learn: with a part picked, the next MIDI control is bound to it.
    inputs.intercept = [this](const engine::ControlEvent& e) {
        if (!suppress_control_.empty()) {
            if (now_ms() < suppress_until_ms_ && e.control.view() == suppress_control_) {
                return true; // the rest of the learned gesture (a CC sweep, the release)
            }
            suppress_control_.clear();
        }
        auto learned = top_bar_.learn().take(e);
        if (!learned) {
            return false;
        }
        suppress_control_ = learned->control;
        suppress_until_ms_ = now_ms() + 500.0;
        // Not from inside the mapping: the manager is mapping this event.
        juce::MessageManager::callAsync([safe = juce::Component::SafePointer<FrameComponent>(this), l = *learned] {
            if (safe != nullptr) {
                safe->apply_learned(l.control, l.app);
            }
        });
        return true;
    };
}

void FrameComponent::detach_inputs()
{
    if (inputs_ != nullptr) {
        inputs_->on_app_action = nullptr;
        inputs_->intercept = nullptr;
    }
    inputs_ = nullptr;
    top_bar_.set_mapping(nullptr);
}

void FrameComponent::apply_learned(const std::string& control, const std::string& app)
{
    if (inputs_ == nullptr) {
        return;
    }
    const auto tag = juce::String(ui::learn_tag_text(control));
    apply_mapping(ui::learn_binding(inputs_->mapper().mapping(), control, app),
                  tag + " > " + juce::String(app).toUpperCase().replace("_", " "));
}

void FrameComponent::apply_mapping(engine::Mapping mapping, const juce::String& done)
{
    if (inputs_ == nullptr) {
        return;
    }
    inputs_->set_mapping(std::move(mapping));
    top_bar_.set_mapping(&inputs_->mapper().mapping());
    if (mapping_file_ == juce::File() || platform::save_mapping_file(inputs_->mapper().mapping(), mapping_file_)) {
        post_message(done + ", SAVED", ui::MessageKind::info);
    } else {
        post_message(done + ", COULD NOT SAVE THE MAPPING", ui::MessageKind::failure);
    }
}

} // namespace pun::app
