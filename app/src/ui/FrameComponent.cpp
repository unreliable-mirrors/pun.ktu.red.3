// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FrameComponent.h"

#include "BuildInfo.h"
#include "FactorySounds.h"
#include "FilePicker.h"
#include "LayerCache.h"
#include "Shortcut.h"
#include "TextCache.h"
#include "UiClock.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <pun/platform/app_folders.hpp>
#include <pun/platform/mapping_file.hpp>
#include <pun/engine/version.hpp>
#include <pun/ui/demo_learn.hpp>
#include <pun/ui/demo_settings.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#include <objbase.h> // CoInitializeEx: the shell opens the manual off the message thread (issue #366)
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <pthread.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>

namespace pun::app {

namespace {

// HELP (issue #366): every press in the frame, children included, to mark
// the part touched last. Only presses: the other callbacks stay empty.
class PressListener final : public juce::MouseListener {
public:
    explicit PressListener(std::function<void(const juce::Component*)> fn) : fn_(std::move(fn)) {}
    void mouseDown(const juce::MouseEvent& e) override { fn_(e.eventComponent); }

private:
    std::function<void(const juce::Component*)> fn_;
};

// Issue #451: a pointer came up (the frame and every child).
class ReleaseListener final : public juce::MouseListener {
public:
    explicit ReleaseListener(std::function<void()> fn) : fn_(std::move(fn)) {}
    void mouseUp(const juce::MouseEvent&) override { fn_(); }

private:
    std::function<void()> fn_;
};

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

void place(juce::Component& c, const ui::Rect& r)
{
    c.setBounds(to_juce(r));
    c.setVisible(!r.empty());
}

const std::array<int, ui::tab_count> tab_keys{juce::KeyPress::F1Key, juce::KeyPress::F2Key, juce::KeyPress::F3Key,
                                                   juce::KeyPress::F4Key};

// The frame's time for the model, the gestures and the blocks' ticks: the
// UI clock (issue #166; the real clock in the app).
double now_ms()
{
    return ui_clock::now_ms();
}

// Timing measurements (the tick's and paints' cost, the GL thread): the real clock.
double real_ms()
{
    return juce::Time::getMillisecondCounterHiRes();
}

} // namespace

// ---------------------------------------------------------------------------

// --measure-components (issue #204): a transparent, click-through component
// over its parent, placed just above a component in the z-order (and one at
// the bottom of each parent, for the parent's own paint). Its paint marks the
// time, so the time since the previous mark is the paint of the component
// under it. For a full repaint only (a partial one skips probes), and each
// probe adds its own cost (about 0.01 ms): compare blocks with each other,
// not with the paint time without probes.
class FrameComponent::PaintProbe : public juce::Component {
public:
    explicit PaintProbe(FrameComponent& owner) : owner_(owner)
    {
        setInterceptsMouseClicks(false, false);
        setWantsKeyboardFocus(false);
    }
    void paint(juce::Graphics&) override
    {
        // The bottom probe of a block marks the block's own paint; any other
        // the component just under it now (overlays move to the front).
        auto* parent = getParentComponent();
        if (parent == nullptr) {
            return;
        }
        const int i = parent->getIndexOfChildComponent(this);
        if (i == 0 && parent != &owner_) {
            owner_.probe_mark(parent);
            return;
        }
        auto* below = i > 0 ? parent->getChildComponent(i - 1) : nullptr;
        owner_.probe_mark(dynamic_cast<PaintProbe*>(below) != nullptr ? nullptr : below);
    }

private:
    FrameComponent& owner_;
};

void FrameComponent::add_probes()
{
    probes_.clear();
    probe_times_.clear();
    probe_times_.push_back({this, "before the blocks (visuals, frame clear)"});
    // Each component down to depth 3 gets a probe above it, and each with
    // children a probe at its bottom (its own paint).
    std::function<void(juce::Component&, const juce::String&, int)> add = [&](juce::Component& parent,
                                                                             const juce::String& path, int depth) {
        std::vector<juce::Component*> children;
        for (auto* c : parent.getChildren()) {
            if (dynamic_cast<PaintProbe*>(c) == nullptr) {
                children.push_back(c);
            }
        }
        if (children.empty()) {
            return;
        }
        if (&parent != this) {
            auto bottom = std::make_unique<PaintProbe>(*this);
            parent.addAndMakeVisible(*bottom, 0);
            bottom->setBounds(parent.getLocalBounds());
            probes_.push_back(std::move(bottom));
        }
        for (auto* c : children) {
            juce::String name = typeid(*c).name();
            name = name.fromLastOccurrenceOf("::", false, false).fromLastOccurrenceOf(" ", false, false);
            if (c->getName().isNotEmpty()) {
                name << "'" << c->getName() << "'";
            }
            name = path.isEmpty() ? name : path + ">" + name;
            probe_times_.push_back({c, name});
            auto probe = std::make_unique<PaintProbe>(*this);
            parent.addAndMakeVisible(*probe, parent.getIndexOfChildComponent(c) + 1);
            probe->setBounds(parent.getLocalBounds());
            probes_.push_back(std::move(probe));
            if (depth < options_.measure_components_depth) {
                add(*c, name, depth + 1);
            }
        }
    };
    add(*this, {}, 0);
}

void FrameComponent::probe_mark(juce::Component* block)
{
    const double now = real_ms();
    for (auto& p : probe_times_) {
        if (p.block == block) {
            const double ms = now - probe_last_ms_;
            p.total_ms += ms;
            p.max_ms = std::max(p.max_ms, ms);
            break;
        }
    }
    probe_last_ms_ = now;
}

juce::String FrameComponent::probe_report()
{
    if (probe_times_.empty() || probe_paints_ == 0) {
        return {};
    }
    auto sorted = probe_times_;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.total_ms > b.total_ms; });
    std::function<int(const juce::Component&)> count = [&](const juce::Component& c) {
        int n = 0;
        for (auto* k : c.getChildren()) {
            if (k->isVisible() && !k->getBounds().isEmpty() && dynamic_cast<PaintProbe*>(k) == nullptr) {
                n += 1 + count(*k);
            }
        }
        return n;
    };
    juce::String s;
    s << "  per block (" << count(*this) << " components shown, " << static_cast<int>(probes_.size())
      << " probes; mean / max ms over " << static_cast<juce::int64>(probe_paints_) << " paints):";
    for (const auto& p : sorted) {
        const double mean = p.total_ms / static_cast<double>(probe_paints_);
        if (mean >= 0.02 || p.max_ms >= 1.0) {
            s << " " << p.name << " " << juce::String(mean, 3) << " / " << juce::String(p.max_ms, 2) << ";";
        }
    }
    for (auto& p : probe_times_) {
        p.total_ms = 0.0;
        p.max_ms = 0.0;
    }
    probe_paints_ = 0;
    return s;
}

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
    text_cache::draw(g, title_, area.removeFromTop(24), juce::Justification::topLeft, true, c);
    if (detail_.isNotEmpty()) {
        const juce::Colour d = dim_ ? theme::dim(theme::lavender) : theme::lavender;
        g.setColour(d);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, detail_, area.removeFromTop(20), juce::Justification::topLeft, true, d);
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

// Noted strings made per tick (issue #150): a new string is 0.05-0.2 ms;
// a step at 120 BPM is 18 ticks at 144 Hz, room for 36.
constexpr int warm_per_tick = 2;

// Frame timing: a thread's CPU time, and the clock that scales it to ms.
// Windows: cycles (QueryThreadCycleTime) against the TSC, the thread kept
// as a duplicated HANDLE. Elsewhere: nanoseconds of the thread's CPU clock
// (Linux: pthread_getcpuclockid; macOS: the Mach thread's times) against the
// steady clock, the thread kept as its pthread_t.
#if defined(_WIN32)
void* this_thread() noexcept
{
    return GetCurrentThread(); // a pseudo-handle, valid on this thread
}

void* keep_this_thread() noexcept
{
    HANDLE handle = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle,
                        THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0) == 0) {
        return nullptr;
    }
    return handle;
}

void release_thread(void* thread) noexcept
{
    if (thread != nullptr) {
        CloseHandle(static_cast<HANDLE>(thread));
    }
}

std::uint64_t thread_cycles(void* thread)
{
    ULONG64 cycles = 0;
    if (thread != nullptr) {
        (void)QueryThreadCycleTime(static_cast<HANDLE>(thread), &cycles);
    }
    return cycles;
}

std::uint64_t cycle_clock() noexcept
{
    return __rdtsc();
}
#else
void* this_thread() noexcept
{
    return reinterpret_cast<void*>(pthread_self());
}

void* keep_this_thread() noexcept
{
    return this_thread();
}

void release_thread(void*) noexcept {}

#if defined(__APPLE__)
// macOS has no pthread_getcpuclockid: the thread's user + system time from
// its Mach port (microseconds), as nanoseconds.
std::uint64_t thread_cycles(void* thread)
{
    if (thread == nullptr) {
        return 0;
    }
    const mach_port_t port = pthread_mach_thread_np(reinterpret_cast<pthread_t>(thread));
    thread_basic_info_data_t info{};
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(port, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count) != KERN_SUCCESS) {
        return 0;
    }
    const auto us = [](const time_value_t& t) {
        return static_cast<std::uint64_t>(t.seconds) * 1'000'000u + static_cast<std::uint64_t>(t.microseconds);
    };
    return (us(info.user_time) + us(info.system_time)) * 1000u;
}
#else
std::uint64_t thread_cycles(void* thread)
{
    clockid_t clock{};
    timespec t{};
    if (thread == nullptr || pthread_getcpuclockid(reinterpret_cast<pthread_t>(thread), &clock) != 0 ||
        clock_gettime(clock, &t) != 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(t.tv_sec) * 1'000'000'000u + static_cast<std::uint64_t>(t.tv_nsec);
}
#endif

std::uint64_t cycle_clock() noexcept
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
#endif

} // namespace

FrameComponent::FrameComponent(ui::ViewModel& model, Options options)
    : model_(model),
      options_(options),
      top_bar_(model),
      visuals_(std::make_unique<VisualsController>(
          model, VisualsController::Options{options.opengl, options.demo_visuals, options.visuals_settings})),
      tracks_row_(model),
      midi_fx_row_(model),
      clip_bar_(model),
      track_fx_(model),
      master_tab_(model),
      modulators_(model),
      sound_in_(model),
      loader_(model, sound_in_.sound_in()),
      sound_picker_(model),
      save_sound_(model),
      keymap_editor_(model),
      scenes_(model),
      chain_(model),
      export_panel_(model),
      hum_panel_(model),
      from_set_(model),
      bottom_content_("CONTEXT", theme::green)
{
    setOpaque(true);
    getProperties().set(layer_cache::root_property, true); // issue #204: the frame's own repaints draw the layers
    setWantsKeyboardFocus(true);
    // Full-screen visuals under the bar's strip (issue #89): added first.
    addChildComponent(visuals_->full());
    for (auto* c : std::initializer_list<juce::Component*>{&top_bar_, &visuals_->left(), &visuals_->right(), &tracks_row_,
                                                          &midi_fx_row_, &midi_fx_row_.detail(), &sound_in_, &recent_, &clip_bar_, &scenes_,
                                                          &bottom_content_, &switcher_tiles_}) {
        addAndMakeVisible(*c);
    }
    addChildComponent(clip_bar_.recent()); // RECENT CLIPS opens over the column (issue #85)
    addChildComponent(scenes_.clip_list()); // a cell's clip list, over the whole frame (issue #328)
    addChildComponent(track_fx_);         // F2 (issue #86)
    addChildComponent(master_tab_);       // F4 (issue #87)
    addChildComponent(modulators_);       // F3 (issue #120)
    addChildComponent(chain_);            // CONTEXT in SCENES: the SONG CHAIN (issue #146)
    addChildComponent(export_panel_);     // EXPORT, above the chain (issue #160)
    // The VIS strip over the bar and its GIF picker, on top (issue #89).
    addChildComponent(visuals_->strip());
    addChildComponent(visuals_->picker());
    addChildComponent(sound_picker_); // SOUNDS... (issue #182), over the SOUND block
    addChildComponent(save_sound_);   // SAVE SOUND (issue #194), over it
    addChildComponent(get_voices_);   // GET VOICES... (issue #394), over the SOUND block
    addChildComponent(keymap_editor_); // the keymap editor (issue #201), over the SOUND block
    addChildComponent(from_set_);      // FROM SET (issue #450), in SHAPE's place
    addChildComponent(hum_panel_); // HUM TO CLIP's preview (issue #356), under the TRACKS row
    addChildComponent(mappings_); // MAPPINGS... (issue #181), over the blocks under the bar
    addChildComponent(licence_);  // LICENCE... (issue #210), over the blocks under the bar
    bottom_.set(options_.bottom);
    switcher_tiles_.setOpaque(true);
    // A click on a tile is an F key's press, the mouse-up its release (#154).
    switcher_tiles_.set_learn(&top_bar_.learn());
    switcher_tiles_.on_press = [this](ui::Tab tab) { tab_press(tab, true, ui::Source::mouse); };
    switcher_tiles_.on_release = [this](ui::Tab tab) { tab_press(tab, false, ui::Source::mouse); };
    top_bar_.on_toggle_view = [this] { toggle_view(); };
    top_bar_.on_toggle_visuals = [this] { toggle_fullscreen(); };
    // VISUALS (issue #89): hold VIS for the strip; messages in the bar's slot;
    // OFF gives the column the width; LOAD GIF...; VIS || when frozen.
    top_bar_.on_hold_visuals = [this] { visuals_->open_strip(true); };
    visuals_->set_learn(&top_bar_.learn());
    visuals_->post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    visuals_->on_layout_changed = [this] { apply_layout(); };
    visuals_->on_open_file = [this] { open_gif_file(); };
    visuals_->on_paused = [this](bool paused) { top_bar_.set_vis_paused(paused); };
    visuals_->request_gl_repaint = [this] {
        if (gl_visuals_) {
            gl_.triggerRepaint();
        }
    };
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
                          "FORGOT " + juce::String(juce::CharPointer_UTF8(ui::app_action_words(app).text.c_str())));
        }
    };
    // MAPPINGS... (issue #181, ADR 0206): the set menu opens the panel over
    // the frame under the bar; its changes are saved as a learn's.
    top_bar_.on_open_mappings = [this] { open_mappings(); };
    mappings_.on_change = [this](engine::Mapping mapping, const juce::String& done) {
        apply_mapping(std::move(mapping), done);
    };
    mappings_.on_close = [this] { grabKeyboardFocus(); };
    // ABOUT... (issue #401, ADR 0421; LICENCE..., issue #210, ADR 0241): the
    // app's facts, credits and licences, from the logo menu or the app actions
    // "about" and "licence"; over the frame under the bar, as MAPPINGS... is.
    top_bar_.on_open_about = [this] { open_about(); };
    // HELP (issue #366, ADR 0402, 0405): the bar's ? opens the manual PDF at
    // what is on screen; a press marks the part of the frame touched last.
    top_bar_.on_help = [this] { open_help(); };
    // Issue #382 (ADR 0408): the logo menu's help items and the ? held's menu.
    top_bar_.on_feedback = [this](ui::FeedbackItem item) { feedback(item); };
    help_presses_ = std::make_unique<PressListener>([this](const juce::Component* c) { help_pressed(c); });
    addMouseListener(help_presses_.get(), true);
    // Set-wide UNDO (issue #451, ADR 0477): a drag is one step, from the press
    // (a pointer down) to the release.
    model_.history().set_pointer_probe([] { return juce::Desktop::getInstance().getNumDraggingMouseSources() > 0; });
    undo_releases_ = std::make_unique<ReleaseListener>([this] { model_.history().pointer_released(); });
    addMouseListener(undo_releases_.get(), true);
    licence_.on_close = [this] { grabKeyboardFocus(); };
    {
        auto build = build_info();
        build.version = JUCE_APPLICATION_VERSION_STRING;
        licence_.set_build(std::move(build));
    }
    licence_.on_open_url = [this](const std::string& url) { launch_url(url); };
    licence_.on_copy = [this](const std::string& text) {
        if (copy_text) {
            copy_text(text);
        } else {
            juce::SystemClipboard::copyTextToClipboard(juce::String::fromUTF8(text.c_str()));
        }
        post_message(juce::String(std::string(ui::about_copied_message)), ui::MessageKind::info);
    };
    licence_.on_get_voices = [this] { open_get_voices(); };
    licence_.running_info = [this] {
        if (running_info) {
            return running_info();
        }
        // Without the app's hook (tests): what REPORT A BUG knows.
        const ui::SystemInfo s = audio_info ? audio_info() : ui::SystemInfo{};
        ui::RunningInfo r;
        r.driver = s.driver_type;
        r.sample_rate = s.sample_rate;
        r.block_size = s.buffer_size;
        return r;
    };
    licence_.list_voices = [this] {
        if (options_.demo_about == "voices") {
            return ui::demo_voice_credits(); // debug: made up, nothing read
        }
        return neural_voice_credits();
    };
    top_bar_.set_view(options_.view);
    top_bar_.set_fullscreen(options_.fullscreen);
    if (options_.learn) {
        top_bar_.set_learn(true);
    }
    // The TRACKS row (issue #80): MIDI learn is the bar's session; its
    // messages go to the bar's slot.
    tracks_row_.set_learn(&top_bar_.learn());
    tracks_row_.return_focus = [this] { grabKeyboardFocus(); };
    tracks_row_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    // SOUND IN and RECENT SOUNDS (issue #81): MIDI learn is the bar's session.
    sound_in_.set_learn(&top_bar_.learn());
    sound_in_.on_load = [this] { latch_context(); };
    recent_.set_learn(&top_bar_.learn());
    // A pick loads into the selected track; after LOAD INTO A / B, into that
    // sound, the rest of its zone kept (issue #102).
    recent_.on_pick = [this](std::size_t row) {
        const bool zone = load_into_.has_value();
        const auto into = zone ? load_into_slot_ : engine::SoundSlot::a;
        end_load_into();
        load_recent(row, model_.state().selected, into, zone);
    };
    recent_.on_open_file = [this] {
        const bool zone = load_into_.has_value();
        const auto into = zone ? load_into_slot_ : engine::SoundSlot::a;
        end_load_into();
        open_file(model_.state().selected, into, zone);
    };
    sound_in_.shape().on_load_into = [this](engine::SoundSlot into) { start_load_into(into); };
    // SOUNDS... (issue #182, ADR 0208): the factory sounds picker over the SOUND
    // block; a loaded sound names the track.
    sound_in_.on_sounds = [this] { open_sounds(); };
    sound_in_.shape().on_sounds = [this] { open_sounds(); };
    // SPEECH (issue #353): its voices, languages and renders.
    sound_in_.shape().speech().return_focus = [this] { grabKeyboardFocus(); };
    sound_in_.shape().speech().set_speech(&speech_work_, speech_kit_.voices, speech_kit_.languages);
    // Issue #186: SLICE TO CLIP's message.
    sound_in_.shape().post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    sound_picker_.set_library(&factory_sounds());
    sound_picker_.set_learn(&top_bar_.learn());
    sound_picker_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    sound_picker_.on_rename = [this](std::size_t track, const std::string& name) { tracks_row_.rename_track(track, name); };
    // SAVE SOUND (issue #194, ADR 0223): in SHAPE and the picker's header; the
    // box over the SOUND block asks for the name and the category.
    sound_in_.shape().on_save_sound = [this] { open_save_sound(); };
    // HUM TO CLIP (issues #356, #360; ADR 0385): HUM on the CLIP BAR opens the
    // panel under the TRACKS row, on the FROM used last (issue #357).
    clip_bar_.on_hum = [this] { toggle_hum(); };
    hum_panel_.track_sound = [this] { return hum_track_sound(); };
    hum_panel_.on_open_settings = [this] {
        if (on_open_settings) {
            on_open_settings();
        }
    };
    hum_panel_.set_learn(&top_bar_.learn());
    hum_panel_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    hum_panel_.on_open_changed = [this](bool open) {
        clip_bar_.set_hum_open(open);
        raise_hum();
    };
    // FROM SET (issue #450, ADR 0474): another set in SHAPE's place; its
    // copies edit the TRACKS row in place.
    from_set_.set_learn(&top_bar_.learn());
    from_set_.this_row = [this]() -> const ui::TrackList& { return tracks_row_.track_list(); };
    from_set_.edit_row = [this](const std::function<void(ui::TrackList&)>& edit) { tracks_row_.edit_row(edit); };
    from_set_.recent_sets = [this] { return sets_ != nullptr ? sets_->recent_menu() : ui::RecentSetMenu{}; };
    from_set_.current_set = [this] { return sets_ != nullptr ? sets_->path() : std::filesystem::path{}; };
    from_set_.choose_file = [this](std::function<void(std::filesystem::path)> chosen) {
        const juce::File start = sets_ != nullptr && !sets_->folder().empty()
                                     ? juce::File(juce::String(sets_->folder().wstring().c_str()))
                                     : juce::File();
        file_picker::open_file(from_set_chooser_, "FROM SET: PICK A SET", start, "*.punk3;*.punset",
                               std::filesystem::temp_directory_path() / "pun-from-set",
                               [chosen = std::move(chosen)](const juce::File& file, const juce::String&) {
                                   if (file != juce::File()) {
                                       chosen(std::filesystem::path(file.getFullPathName().toWideCharPointer()));
                                   }
                               });
    };
    from_set_.on_open_changed = [this](bool) {
        apply_layout();
        grabKeyboardFocus(); // Esc comes here
    };
    // The keymap editor (issue #201, ADR 0233): EDIT KEYMAP in SHAPE opens it
    // over the SOUND block; open, the bottom row folds on a short window.
    sound_in_.shape().on_edit_keymap = [this](engine::SoundSlot slot) { open_keymap_editor(slot); };
    keymap_editor_.set_learn(&top_bar_.learn());
    keymap_editor_.on_open_changed = [this](bool) {
        apply_layout();
        grabKeyboardFocus(); // Esc comes here
    };
    keymap_editor_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    sound_picker_.on_save_sound = [this] { open_save_sound(); };
    save_sound_.set_folder(default_sounds_folder());
    sound_picker_.set_folder(default_sounds_folder()); // issue #195: the MINE tab
    sound_picker_.set_packs_folder(platform::default_packs_folder()); // issue #245: the INSTRUMENTS tab
    // Issue #349 (ADR 0413): a VOICES pack unpacks into the voices folder; its
    // voices are in SPEECH's VOICE at once.
    sound_picker_.set_voices_folder(voices_folder());
    sound_picker_.list_voices = [] { return speech_voice_items(); };
    sound_picker_.data_folder_use = speech_data_folder_use(); // issue #396
    const auto voices_installed = [this](std::vector<ui::PickItem> voices) {
        speech_kit_.voices = std::move(voices);
        speech_kit_.languages = speech_language_items(); // issue #427: a pack's languages, as listed
        sound_in_.shape().speech().set_speech(&speech_work_, speech_kit_.voices, speech_kit_.languages);
        sound_in_.shape().speech().repaint();
    };
    sound_picker_.on_voices_installed = voices_installed;
    // GET VOICES... (issue #394, ADR 0416): the VOICES packs on dl.ktu.red,
    // downloaded into the same folder; opened from SPEECH's VOICE list and the
    // INSTRUMENTS tab.
    get_voices_.set_voices_folder(voices_folder());
    get_voices_.list_voices = [] { return speech_voice_items(); };
    get_voices_.data_folder_use = speech_data_folder_use();
    get_voices_.on_voices_installed = voices_installed; // and after a REMOVE (issue #426)
    get_voices_.release_voices = [](const std::filesystem::path& folder) { speech_release_voices(folder); };
    get_voices_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    sound_picker_.on_get_voices = [this] { open_get_voices(); };
    sound_in_.shape().speech().on_get_voices = [this] { open_get_voices(); };
    sound_picker_.return_focus = [this] { grabKeyboardFocus(); }; // RENAME typed
    save_sound_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    save_sound_.return_focus = [this] { grabKeyboardFocus(); };
    sound_in_.on_message = [this](const std::string& text, ui::MessageKind kind) {
        post_message(juce::String(text), kind);
    };
    // The MIDI FX row (issue #84): MIDI learn is the bar's session; an effect's
    // detail takes its 160 px from SOUND, so the frame lays out again.
    midi_fx_row_.set_learn(&top_bar_.learn());
    midi_fx_row_.on_detail_changed = [this] { apply_layout(); };
    midi_fx_row_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    // --demo-midi-fx: a real chain on the selected track (engine state), an
    // arp's steps in the view state.
    // A demo's modulators, their outputs made up (issues #305, #306).
    const auto demo_modulators = [this](const std::vector<std::pair<std::size_t, engine::ModulatorSettings>>& bank) {
        if (bank.empty()) {
            return;
        }
        for (const auto& [m, settings] : bank) {
            (void)model_.set_modulator(m, settings);
        }
        model_.set_modulators_overlay([](ui::ViewModel::ModulatorsView& v, double now) {
            for (std::size_t m = 0; m < engine::modulator_count; ++m) {
                v.output[m] = ui::demo_modulator_output(v.settings, m, now, 120.0); // a MACRO from its inputs (#441)
                v.sounding[m] = v.settings[m].type != engine::ModType::none && v.settings[m].on;
            }
        });
    };
    // --demo-tracks selects track 02 (load_demo below); select it first, so
    // the demos that put engine state on the selected track (--demo-shape,
    // --demo-midi-fx, ...) put it there (issue #385).
    if (options_.demo_tracks) {
        (void)model_.select_track(1);
        (void)model_.update(now_ms());
    }
    if (options_.demo_midi_fx) {
        const auto& d = *options_.demo_midi_fx;
        const auto sel = model_.state().selected;
        demo_modulators(d.modulators);
        for (const auto type : d.chain) {
            (void)model_.add_midi_fx(sel, type);
        }
        for (const auto& [slot, on] : d.off) {
            (void)model_.set_midi_fx_on(sel, slot, on);
        }
        for (const auto& [slot, p] : d.params) {
            (void)model_.set_midi_fx_param(sel, slot, p.first, p.second);
        }
        (void)model_.set_midi_fx_bypass(sel, d.bypass);
        if (d.clip) { // issue #446: a clip on the track, so PRINT shows
            engine::ClipContents c;
            c.name = "RIFF";
            c.beats = 4;
            for (const std::uint8_t p : {std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
                engine::ClipNote n;
                n.pitch = p;
                n.start = 0;
                n.length = 4 * engine::ticks_per_beat;
                c.notes.push_back(n);
            }
            (void)model_.add_clip(std::move(c));
        }
        (void)model_.update(now_ms());
        midi_fx_row_.set_keys(d.keys);
        midi_fx_row_.show_demo(d);
    }
    // The CLIP BAR (issue #85): MIDI learn is the bar's session, messages go
    // to the bar's slot, the HEIGHT tile and RECENT CLIPS lay the frame out.
    clip_bar_.set_learn(&top_bar_.learn());
    clip_bar_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    clip_bar_.track_label = [this](std::size_t t) { return track_label(t); };
    // On a short window a MIDI FX detail folds the row to 64 while open;
    // raising the row closes the detail (issue #95: the last one asked wins).
    clip_bar_.on_height = [this] {
        bottom_.next();
        make_room_for_bottom();
        apply_layout();
    };
    clip_bar_.on_unfold = [this] {
        bottom_.set(ui::BottomHeight::normal);
        make_room_for_bottom();
        apply_layout();
    };
    clip_bar_.on_recent_changed = [this] { apply_layout(); };
    // The clip's TEXT (issue #354).
    clip_bar_.return_focus = [this] { grabKeyboardFocus(); };
    clip_bar_.set_speech(&speech_work_);
    chain_.on_height = clip_bar_.on_height; // the SONG CHAIN's HEIGHT (issue #146)
    // Issue #147: + STEP, a long press (400) and â–¶ CHAIN (64) set the height;
    // + CHAIN on a scene shows the chain (CONTEXT) at 400 with the new step
    // selected. Undo in SCENES goes to the side touched last.
    chain_.on_set_height = [this](ui::BottomHeight h) {
        bottom_.set(h);
        make_room_for_bottom();
        apply_layout();
    };
    chain_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    chain_.set_undo_focus(&undo_focus_);
    // EXPORT (issue #160): EXPORT on the line opens the panel; a learned
    // EXPORT or RENDER acts whether or not the chain shows.
    chain_.on_export = [this] { set_export_open(!export_open_); };
    chain_.on_app_action = [this](ui::ChainAction a) {
        if (a == ui::ChainAction::export_panel) {
            set_export_open(!export_open_);
        } else if (a == ui::ChainAction::render) {
            (void)export_panel_.render();
        }
    };
    {
        ExportPanel::Hooks h;
        h.capture = [this] { return sets_ != nullptr ? sets_->capture() : engine::SetState{}; };
        h.set_path = [this] { return sets_ != nullptr ? sets_->path() : std::filesystem::path{}; };
        h.set_name = [this] { return sets_ != nullptr && !sets_->path().empty() ? sets_->name() : std::string(); };
        h.selected_step = [this] { return chain_.selected(); };
        h.scene = [this] {
            // The scene strip's scene, else the playing one, else the one edited last.
            if (scenes_.strip_scene() != engine::no_scene) {
                return scenes_.strip_scene();
            }
            if (model_.scenes().launch.playing != engine::no_scene) {
                return model_.scenes().launch.playing;
            }
            return scenes_.last_edited();
        };
        h.track_count = [this] { return tracks_row_.track_list().count(); };
        h.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
        h.post_done = [this](const juce::String& text, const std::filesystem::path& file) {
            if (file_picker::picks_documents()) { // issue #274: Android shows no folder
                top_bar_.post_message(text, ui::MessageKind::info);
                return;
            }
            top_bar_.post_message(text, ui::MessageKind::info, "OPEN FOLDER", [file] {
                juce::File(juce::String(file.wstring().c_str())).revealToUser();
            });
        };
        h.on_close = [this] { set_export_open(false); };
        export_panel_.set_hooks(std::move(h));
        export_panel_.set_learn(&top_bar_.learn());
        if (!options_.export_folder.empty()) {
            export_panel_.set_base_folder(options_.export_folder);
        }
    }
    scenes_.set_undo_focus(&undo_focus_);
    scenes_.on_added_to_chain = [this](std::size_t index) {
        if (switcher_.shown() != ui::Tab::context) {
            const double now = now_ms();
            switcher_.press(ui::Tab::context, now); // a tap latches CONTEXT: the chain
            switcher_.release(ui::Tab::context, now);
            update_blocks(~0u, now);
        }
        chain_.on_set_height(ui::chain_height_after(ui::ChainHeightCause::add_chain, bottom_.chosen()));
        chain_.select_step(index);
    };
    // TRACK FX (issue #86): MIDI learn is the bar's session; HEIGHT and a tap
    // on a folded effect set the bottom row's height; F4 MASTER latches MASTER.
    track_fx_.set_learn(&top_bar_.learn());
    track_fx_.on_height = clip_bar_.on_height;
    track_fx_.on_unfold = clip_bar_.on_unfold;
    track_fx_.on_open_master = top_bar_.on_open_master;
    track_fx_.track_list = [this]() -> const ui::TrackList& { return tracks_row_.track_list(); }; // issue #257: COMP's KEY
    // --demo-track-fx: effects and channel settings on the selected track
    // (engine state), TRACK FX latched; meters and GR in the view state.
    if (options_.demo_track_fx) {
        const auto& d = *options_.demo_track_fx;
        if (!d.row.empty()) {
            // Issue #257: the TRACKS row the demo names (a COMP's KEY), engine track 0 selected.
            ui::TrackList list(ui::max_tracks, d.row.size());
            for (std::size_t t = 0; t < d.row.size(); ++t) {
                list.rename(t, d.row[t]);
            }
            tracks_row_.set_row(std::move(list));
        }
        const auto sel = model_.state().selected;
        if (d.demo_audio) {
            model_.use_demo_spectrum(); // issue #225: a made-up mix in the spectrum's taps
        }
        for (const auto& [slot, type] : d.fx) {
            (void)model_.set_track_fx(sel, slot, type);
        }
        for (const auto slot : d.off) {
            (void)model_.set_track_fx_on(sel, slot, false);
        }
        for (const auto& [slot, p] : d.params) {
            if (p.first == ui::mix_index) {
                (void)model_.set_track_fx_mix(sel, slot, p.second);
            } else if (p.first == ui::rate_source_index) { // issue #305
                (void)model_.set_track_fx_rate_source(sel, slot, static_cast<std::size_t>(p.second));
            } else {
                (void)model_.set_track_fx_param(sel, slot, p.first, p.second);
            }
        }
        demo_modulators(d.modulators); // issue #305
        (void)model_.set_track_fx_bypass(sel, d.bypass);
        if (d.comp) {
            (void)model_.set_track_comp_on(sel, true);
            (void)model_.set_track_comp_param(sel, engine::CompParam::threshold, -30.0f);
            (void)model_.set_track_comp_param(sel, engine::CompParam::makeup, 4.0f);
        }
        if (d.level_db) {
            (void)model_.set_track_level(sel, *d.level_db);
        }
        if (d.pan) {
            (void)model_.set_track_pan(sel, *d.pan);
        }
        (void)model_.set_track_mute(sel, d.mute);
        (void)model_.set_track_cue(sel, d.cue);
        (void)model_.update(now_ms());
        const double now = now_ms();
        switcher_.press(ui::Tab::track_fx, now); // F2 latched
        switcher_.release(ui::Tab::track_fx, now);
        track_fx_.show_demo(d);
    }
    // MASTER (issue #87): MIDI learn is the bar's session; HEIGHT and a tap on
    // a folded head set the bottom row's height; cued tracks in the TRACKS
    // row's labels and colours.
    master_tab_.set_learn(&top_bar_.learn());
    master_tab_.on_height = clip_bar_.on_height;
    master_tab_.on_unfold = clip_bar_.on_unfold;
    master_tab_.track_label = [this](std::size_t t) { return track_label(t); };
    master_tab_.track_colour = [this](std::size_t t) {
        const auto& list = tracks_row_.track_list();
        const auto pos = list.position_of(t);
        return pos ? theme::track_colour(list.colour_at(*pos)) : theme::track_colour(t);
    };
    // Issue #226: the spectrum's chips follow the TRACKS row and its scroll;
    // a 5th track refused says so in the message slot.
    master_tab_.track_list = [this]() -> const ui::TrackList& { return tracks_row_.track_list(); };
    master_tab_.row_offset = [this] { return tracks_row_.row_scroll().offset(); };
    master_tab_.on_note = [this](const juce::String& text) { post_message(text, ui::MessageKind::info); };
    // --demo-master: engine settings, MASTER latched; meters, GR, the outputs
    // and the click's count-in in the view state, a live cue pair in the
    // polled view.
    if (options_.demo_master) {
        const auto& d = *options_.demo_master;
        if (d.comp) {
            (void)model_.set_master_comp_on(true);
            (void)model_.set_master_comp_param(engine::CompParam::threshold, -24.0f);
            (void)model_.set_master_comp_param(engine::CompParam::makeup, 3.0f);
        }
        if (d.limit_off) {
            (void)model_.set_master_limit_on(false);
        }
        if (d.level_db) {
            (void)model_.set_master_level(*d.level_db);
        }
        for (const auto t : d.cued) {
            (void)model_.set_track_cue(t, true);
        }
        if (d.click) {
            model_.set_click_on(true);
            (void)model_.set_count_in_bars(1);
        }
        if (d.cue_live) {
            model_.set_master_overlay([](ui::ViewModel::MasterTabView& v) { v.cue_live = true; });
        }
        model_.report_outputs(ui::demo_outputs(d));
        if (d.name == "lost") { // issue #104: as the app posts the adapter's cue problem
            post_message("CUE DEVICE LOST: HEADPHONES (REALTEK). CUED TRACKS ARE ON MAIN.", ui::MessageKind::failure);
        }
        if (d.spectrum) {
            // Issue #226: real sound for the spectrum: tracks 1-4 oscillators
            // holding a note each (the master fader is down: MAIN's tap is
            // before it, so the speakers stay quiet).
            ui::TrackList row(ui::max_tracks, 4);
            struct Voice {
                engine::OscWave wave;
                int oct;
                std::uint8_t note;
                const char* name;
            };
            const std::array<Voice, 4> voices{{{engine::OscWave::saw, -1, 45, "BASS_SAW"},
                                               {engine::OscWave::square, 0, 57, "SQUARE"},
                                               {engine::OscWave::triangle, 1, 64, "TRI_LEAD"},
                                               {engine::OscWave::noise, 0, 60, "NOISE"}}};
            for (std::size_t t = 0; t < voices.size(); ++t) {
                row.rename(t, voices[t].name);
                (void)model_.make_osc(t);
                if (auto zone = model_.track_zone(t)) {
                    zone->osc.wave = voices[t].wave;
                    zone->osc.oct = voices[t].oct;
                    (void)model_.publish_zone(t, *zone);
                }
                (void)model_.play_note(t, voices[t].note, 0.8f, true);
            }
            tracks_row_.set_row(std::move(row));
        }
        (void)model_.update(now_ms());
        const double now = now_ms();
        switcher_.press(ui::Tab::master, now); // F4 latched
        switcher_.release(ui::Tab::master, now);
        master_tab_.show_demo(d);
    }
    // MODULATORS (issue #120): MIDI learn is the bar's session; HEIGHT and a
    // tap on a mini tile set the bottom row's height.
    modulators_.set_learn(&top_bar_.learn());
    modulators_.on_height = clip_bar_.on_height;
    modulators_.on_unfold = clip_bar_.on_unfold;
    // The target list's stripes in the TRACKS row's colours (issue #124).
    modulators_.track_colour = master_tab_.track_colour;
    // --demo-modulators: a bank in the engine, MODULATORS latched; the
    // outputs drawn from the settings (no device needed), and the target
    // list's readouts from them (issue #124).
    if (options_.demo_modulators) {
        const auto& d = *options_.demo_modulators;
        ui::demo_modulators_setup(model_, d);
        if (d.outputs) {
            model_.set_modulators_overlay([this](ui::ViewModel::ModulatorsView& v, double now) {
                for (std::size_t m = 0; m < engine::modulator_count; ++m) {
                    v.output[m] = ui::demo_modulator_output(v.settings, m, now, 120.0); // a MACRO from its inputs (#441)
                    v.step[m] = ui::demo_modulator_step(v.settings[m], now, 120.0); // issue #123
                    v.sounding[m] = v.settings[m].type != engine::ModType::none && v.settings[m].on;
                }
                ui::demo_scene_overlay(v, model_.scenes(), *options_.demo_modulators); // issue #259
                ui::demo_mod_readouts(
                    v, [this](const engine::ModAddress& a) { return model_.mod_target_kind(a); },
                    model_.mod_selected_track(),
                    [this](const engine::ModAddress& a, std::uint8_t kind) -> std::optional<float> {
                        // Issue #126: from what the controls show.
                        return brackets_ ? brackets_->shown_base(a, kind) : std::nullopt;
                    });
            });
        }
        (void)model_.update(now_ms());
        const double now = now_ms();
        switcher_.press(ui::Tab::modulators, now); // F3 latched
        switcher_.release(ui::Tab::modulators, now);
        modulators_.show_demo(d);
    }
    // SCENES (issue #88): the â–  row and the grid under the TRACKS row, its
    // columns the row's; MIDI learn is the bar's session.
    scenes_.set_learn(&top_bar_.learn());
    chain_.set_learn(&top_bar_.learn()); // the SONG CHAIN's actions (issue #149)
    scenes_.set_row(&tracks_row_.track_list(), &tracks_row_.row_scroll());
    scenes_.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    scenes_.return_focus = [this] { grabKeyboardFocus(); };
    scenes_.scroll_tracks = [this](int cells) {
        const auto offset = static_cast<long long>(tracks_row_.row_scroll().offset()) + cells;
        tracks_row_.scroll_to(static_cast<std::size_t>(std::max(0LL, offset)));
    };
    // --demo-scenes: clips and scenes in the engine, SCENES shown; the
    // tracks' clips and launches over the polled view (no device takes them).
    if (options_.demo_chain && !options_.demo_scenes) {
        options_.demo_scenes = ui::parse_scenes_demo("grid"); // the chain's scenes (issue #146)
    }
    if (options_.demo_scenes) {
        const auto d = *options_.demo_scenes;
        options_.view = ui::View::scenes;
        top_bar_.set_view(options_.view);
        demo_scenes_setup_ = ui::demo_scenes_setup(model_, d);
        if (options_.demo_chain) { // issue #146: a chain over them
            ui::demo_chain_setup(model_, demo_scenes_setup_.scenes, *options_.demo_chain);
        }
        model_.set_scenes_overlay([d, setup = demo_scenes_setup_](ui::ViewModel::ScenesView& v) {
            ui::demo_scenes_view(v, d, setup);
        });
        if (demo_scenes_setup_.put_clip != engine::no_clip) {
            // The CLIP BAR's clip, for PUT (the selected track's).
            model_.set_clip_bar_overlay([clip = demo_scenes_setup_.put_clip](engine::TrackClip* t, engine::ClipUsage*) {
                if (t != nullptr && t->current() == engine::no_clip) {
                    t->pending = clip;
                }
            });
        }
        tracks_row_.load_demo();
    }
    // --demo-clip-bar: a sound and a clip on the selected track (engine
    // state); its edits (copy, undo) once the launches have landed.
    std::optional<engine::ClipId> demo_clip;
    engine::ClipContents demo_contents;
    if (options_.demo_clip_bar) {
        const auto& d = *options_.demo_clip_bar;
        const auto sel = model_.state().selected;
        auto zone = ui::demo_shape_zone(ui::ShapeDemo{}, 48000.0);
        if (d.speech) { // issue #354
            zone = ui::with_speech(zone, engine::SoundSlot::a);
            auto settings = zone.speech->settings();
            settings.text = d.sound_text;
            settings.language = d.japanese ? "ja" : settings.language;
            settings.words = d.phrase ? engine::SpeechWords::phrase : engine::SpeechWords::syllables;
            zone.speech = engine::SpeechSound::make(settings);
        }
        (void)model_.publish_zone(sel, zone);
        if (d.add_last_len) {
            // Issue #372: no clip on the track (+ ADD LAST reads NEW n
            // BARS), its length picker open.
        } else if (d.empty) {
            demo_contents.beats = engine::clip_beats_per_bar;
            demo_contents.name = "CLIP_013";
        } else {
            demo_contents = ui::demo_clip_contents();
            demo_contents.name = d.copy ? "CLIP_012 2" : "CLIP_012";
            demo_contents.step = d.step; // the STEP is only the view (ADR 0152)
            demo_contents.text = d.text;
        }
        if (!d.add_last_len) {
            demo_clip = model_.add_clip(demo_contents);
        }
        if (demo_clip && d.linked) {
            (void)model_.launch_clip_on(sel + 1, *demo_clip); // a second use
            (void)model_.set_clip_linked(true);
        }
        // The launches land when the audio thread takes them; without a
        // device (snapshots) the demo shows them as landed, with its uses.
        if (demo_clip) {
            model_.set_clip_bar_overlay([sel, id = *demo_clip, linked = d.linked](engine::TrackClip* t, engine::ClipUsage* u) {
                if (t != nullptr && t->current() == engine::no_clip) {
                    t->pending = id;
                }
                if (u != nullptr && u->tracks.empty()) {
                    u->tracks.push_back(static_cast<std::uint32_t>(sel));
                    if (linked) {
                        u->tracks.push_back(static_cast<std::uint32_t>(sel + 1));
                        u->linked = true;
                    }
                }
            });
        }
        demo_clip_at_ms_ = now_ms() + 900.0;
    }
    // --demo-shape (issue #82): a generated sound published to the selected
    // track (real engine state: it is shaped and its key found), playheads
    // in the view state.
    std::shared_ptr<const engine::SamplerZone> demo_zone;
    if (options_.demo_shape) {
        demo_zone = std::make_shared<const engine::SamplerZone>(ui::demo_shape_zone(*options_.demo_shape, 48000.0));
        (void)model_.publish_zone(model_.state().selected, *demo_zone);
        if (options_.demo_shape->vari) {
            (void)model_.set_track_vari(model_.state().selected, 1.5f); // "-vari" (issue #297)
        }
        sound_in_.shape().set_demo_drag(options_.demo_shape->drag);
        sound_in_.shape().controls().set_page(options_.demo_shape->page); // "-p<n>" (issue #83)
        if (options_.demo_shape->filter_env) {
            // "fenv" (issue #152); "fm" the FM view (issue #171); "pitchenv" the PITCH view (issue #358)
            sound_in_.shape().controls().set_env_view(options_.demo_shape->fm          ? ui::EnvView::fm
                                                      : options_.demo_shape->pitch_env ? ui::EnvView::pitch
                                                                                       : ui::EnvView::filter);
        }
        if (options_.demo_shape->tempo) {
            sound_in_.shape().controls().open_tempo_when_ready(); // "tempo" (issue #174)
        }
        if (options_.demo_shape->osc_strip) {
            sound_in_.shape().controls().open_osc_strip_when_ready(); // "oscstrip" (issue #353)
        }
        if (options_.demo_shape->speech_list) {
            sound_in_.shape().speech().languages_when_ready(); // "speechlist" (issue #353)
        }
        if (options_.demo_shape->speech_voices) {
            sound_in_.shape().speech().voices_when_ready(); // "speechvoices" (issue #431)
        }
        if (options_.demo_shape->warp) {
            sound_in_.shape().controls().warp_edit_when_ready(); // "warp" (issue #191)
        }
        if (options_.demo_shape->remove_b) {
            sound_in_.shape().controls().arm_remove_b_when_ready(); // "removeb" (issue #436)
        }
        if (options_.demo_shape->edit_b) {
            sound_in_.shape().controls().edit_b_when_ready(); // "nob" (issue #447)
        }
        sound_in_.shape().set_demo_view(*options_.demo_shape); // "-zoom", "-whole", "-zooming" (issue #97)
    } else if (options_.demo_tracks && !options_.demo_clip_bar && !options_.demo_sound_in) {
        // --demo-tracks alone: the selected track holds a sound too, so SHAPE
        // draws it (issue #385).
        (void)model_.publish_zone(model_.state().selected, ui::demo_shape_zone(ui::ShapeDemo{}, 48000.0));
    }
    const bool demo_steps = options_.demo_midi_fx && options_.demo_midi_fx->steps;
    if (options_.demo_tracks || options_.demo_sound_in || options_.demo_shape || demo_steps || options_.demo_clip_bar ||
        options_.demo_track_fx || options_.demo_master || options_.demo_scenes || options_.demo_visuals) {
        model_.set_state_overlay([tracks = options_.demo_tracks, solo = options_.demo_solo, sound = options_.demo_sound_in,
                                  shape = options_.demo_shape, keymap_demo = options_.demo_keymap, demo_zone, demo_steps, clip_demo = options_.demo_clip_bar,
                                  demo_clip, demo_contents, fx_demo = options_.demo_track_fx,
                                  master_demo = options_.demo_master, scenes_demo = options_.demo_scenes,
                                  visuals_demo = options_.demo_visuals, visuals_t0 = now_ms(),
                                  chain_demo = options_.demo_chain, chain_t0 = now_ms(),
                                  model = &model_](ui::ViewState& state, double now) {
            // The row's tracks first: it replaces each track's view, and the
            // demos below add to the selected one's (issue #385).
            if (tracks) {
                ui::demo_track_states(state, now);
                if (solo) {
                    ui::demo_solo_states(state); // issue #177
                }
            }
            if (visuals_demo) {
                ui::visuals::demo_state(state, *visuals_demo, now - visuals_t0); // issue #89
            }
            if (scenes_demo) {
                ui::demo_scenes_state(state, model->scenes(), *scenes_demo, now); // issue #88
            }
            if (chain_demo) {
                ui::demo_chain_state(state, model->chain(), *chain_demo, now - chain_t0); // issue #146
            }
            if (master_demo) {
                ui::demo_master_state(state, *master_demo, now); // issue #87
            }
            if (fx_demo) {
                ui::demo_track_fx_state(state, *fx_demo, state.selected, now); // issue #86
            }
            if (clip_demo && demo_clip) {
                state.tracks[state.selected % ui::max_tracks].has_sound = true;
                ui::demo_clip_bar_state(state, *clip_demo, demo_contents, *demo_clip, state.selected, now);
            }
            if (demo_steps) {
                ui::demo_midi_fx_steps(state, state.selected, now);
            }
            if (sound) {
                ui::demo_sound_in_state(state, *sound, now);
            }
            if (shape) {
                if (keymap_demo) {
                    ui::demo_keymap_state(state, *demo_zone, state.selected, now); // issue #201
                } else {
                    // Issue #353: SPEECH's renders are in the engine's zone.
                    const bool now_zone = shape->speech && model->shape().has_zone;
                    ui::demo_shape_state(state, *shape, now_zone ? model->shape().zone : *demo_zone, state.selected, now);
                }
            }
        });
        if (options_.demo_tracks) {
            tracks_row_.load_demo();
        }
    }
    situation_ = situation();

    // A free knob turns the control touched last (issue #131, ADR 0151).
    free_knob_ = std::make_unique<FreeKnobController>(*this);
    free_knob_->read = [this](const std::string& action) { return knob_normal(action); };
    free_knob_->perform = [this](const engine::AppAction& a) { perform_app_action(a); };
    free_knob_->paused = [this] { return top_bar_.learn().on(); };
    free_knob_->rect_of = [this](const std::string& action) -> std::optional<juce::Rectangle<int>> {
        if (modulators_.isShowing()) { // STEP's steps (issue #123)
            if (const auto r = modulators_.knob_rect(action)) {
                return getLocalArea(&modulators_, *r);
            }
        }
        auto& shape = sound_in_.shape();
        if (!shape.isShowing()) {
            return std::nullopt;
        }
        if (const auto r = shape.knob_rect(action)) {
            return getLocalArea(&shape, *r);
        }
        return std::nullopt;
    };
    // Panel knobs (issue #236, ADR 0275): a tapped panel's controls on knobs
    // 1..N; the free knob for the rest.
    panel_knobs_ = std::make_unique<PanelKnobController>(*this);
    panel_knobs_->read = [this](const std::string& action) { return knob_normal(action); };
    panel_knobs_->perform = [this](const engine::AppAction& a) { perform_app_action(a); };
    // Issue #239 (ADR 0279): choices and switches step.
    panel_knobs_->read_choice = [this](const std::string& action) { return choice_index(action); };
    panel_knobs_->set_choice = [this](const std::string& action, int option) { set_choice(action, option); };
    panel_knobs_->paused = [this] { return top_bar_.learn().on(); };
    panel_knobs_->clock = [] { return now_ms(); };
    panel_knobs_->knob_number = [this](const engine::AppAction& knob) { return knob_number(knob); };
    panel_knobs_->knob_count = [this] { return knob_count(); };
    panel_knobs_->add_source(track_fx_, [this] { return track_fx_.knob_panels(); });
    panel_knobs_->add_source(midi_fx_row_, [this] { return midi_fx_row_.knob_panels(); });
    panel_knobs_->add_source(midi_fx_row_.detail(), [this] { return midi_fx_row_.detail().knob_panels(); });
    panel_knobs_->add_source(master_tab_, [this] { return master_tab_.knob_panels(); });  // issue #238
    panel_knobs_->add_source(modulators_, [this] { return modulators_.knob_panels(); });  // issue #238: the editor
    // Issue #237: SHAPE's groups and waves.
    panel_knobs_->add_source(sound_in_.shape(), [this] { return sound_in_.shape().knob_panels(); });
    free_knob_->panel_turn = [this](const engine::AppAction& knob, float delta, double now) {
        return panel_knobs_->turn(knob, delta, now);
    };
    free_knob_->tag_inset = [this](const std::string& action) { return panel_knobs_->tag_inset(action); };
    if (options_.demo_panel_knobs) {
        panel_knobs_->hold_tags(true);
    }
    sound_in_.shape().on_knob_touch = [this](const std::string& action) { free_knob_->touch(action); };
    modulators_.on_knob_touch = [this](const std::string& action) { free_knob_->touch(action); }; // a STEP's step (issue #123)

    // Assign mode (issue #125, ADR 0064): ASN latches it; the overlay over
    // the whole frame, the banner in the top bar's place. The tiles, PAGE,
    // HEIGHT, the switcher and PANIC still take taps.
    assign_ = std::make_unique<AssignOverlay>(model_, *this);
    brackets_ = std::make_unique<ModBracketsDriver>(model_, *this);
    brackets_->set_keep_bases(options_.demo_modulators.has_value());
    modulators_.on_asn = [this](std::size_t m) { assign_->latch(m); };
    // Issue #127: a long press on ASN is one-shot; a held learned ASN pad
    // and a turned knob (learned or free) assign with depth.
    modulators_.on_asn_hold = [this](std::size_t m) { assign_->latch_one_shot(m); };
    modulators_.on_asn_pad = [this](std::size_t m, bool pressed) { assign_->pad(m, pressed, now_ms()); };
    free_knob_->intercept = [this](const engine::AppAction& knob, const std::string& target, float delta) {
        return assign_->free_turn(knob, target, delta);
    };
    panel_knobs_->intercept = [this](const engine::AppAction& knob, const std::string& target, float delta) {
        return assign_->free_turn(knob, target, delta); // issue #236: a panel knob assigns its control
    };
    // Issue #128: the macro knobs K1-K8, PICKUP / JUMP from the mapping; the
    // PICKUP marker on the tiles; MACRO's Knob choice writes the mapping.
    macro_knobs_ = std::make_unique<MacroKnobController>(model_, *free_knob_, *assign_);
    macro_knobs_->mapping = [this]() -> const engine::Mapping* {
        return inputs_ != nullptr ? &inputs_->mapper().mapping() : nullptr;
    };
    modulators_.pickup_hint = [this](std::size_t m) { return macro_knobs_->hint(m); };
    modulators_.on_macro_jump = [this](std::size_t m, bool jump) {
        if (inputs_ != nullptr) {
            apply_mapping(ui::with_macro_jump(inputs_->mapper().mapping(), m, jump),
                          juce::String(std::string(ui::mod_slot_name(m))) + (jump ? " KNOB JUMP" : " KNOB PICKUP"));
        }
    };
    assign_->banner_area = [this]() -> std::optional<juce::Rectangle<int>> {
        if (options_.fullscreen || layout_.top_bar.empty()) {
            return std::nullopt;
        }
        return to_juce(layout_.top_bar);
    };
    assign_->pass_through = [this] {
        std::vector<juce::Rectangle<int>> out;
        if (!layout_.switcher.empty()) {
            out.push_back(to_juce(layout_.switcher));
        }
        if (const auto& panic = top_bar_.bar_layout()[ui::BarPart::panic]; !panic.empty()) {
            out.push_back(to_juce(panic) + top_bar_.getPosition());
        }
        if (modulators_.isShowing()) {
            for (const auto& r : modulators_.assign_pass_rects()) {
                out.push_back(r + modulators_.getPosition());
            }
        }
        return out;
    };
    assign_->asn_area = [this](std::size_t m) -> std::optional<juce::Rectangle<int>> {
        if (!modulators_.isShowing()) {
            return std::nullopt;
        }
        const auto r = modulators_.asn_rect(m);
        return r ? std::optional<juce::Rectangle<int>>(*r + modulators_.getPosition()) : std::nullopt;
    };
    assign_->extra_targets = [this] {
        std::vector<std::pair<std::string, juce::Rectangle<int>>> out;
        if (modulators_.isShowing()) {
            for (auto& [action, r] : modulators_.assign_extra()) {
                out.emplace_back(action, r + modulators_.getPosition());
            }
        }
        return out;
    };
    assign_->post_message = [this](const juce::String& text, bool failure) {
        post_message(text, failure ? ui::MessageKind::failure : ui::MessageKind::info);
    };
    if (options_.demo_modulators) {
        const auto& d = *options_.demo_modulators;
        if (d.assign_tab) {
            const double now = now_ms();
            switcher_.press(*d.assign_tab, now); // the tab the demo assigns on (or shows brackets on, #126)
            switcher_.release(*d.assign_tab, now);
        }
        if (d.assign) {
            assign_->latch(*d.assign);
        }
    }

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
    removeMouseListener(help_presses_.get());
    removeMouseListener(undo_releases_.get());
    model_.history().set_pointer_probe({});
    if (capture_ != nullptr) {
        capture_.reset();
        ui_clock::set({}); // the real clock again (issue #205)
    }
    sets_.reset();
    stopTimer();
    vblank_.reset();
    if (options_.opengl) {
        gl_.detach();
    }
    release_thread(gl_thread_.exchange(nullptr));
}

void FrameComponent::newOpenGLContextCreated()
{
    if (void* thread = keep_this_thread()) {
        release_thread(gl_thread_.exchange(thread));
    }
    visuals_->renderer().context_created(gl_); // the shader (issue #89)
}

void FrameComponent::openGLContextClosing()
{
    visuals_->renderer().context_closing();
    layer_cache::context_closing(*this); // issue #314: no picture outlives the context
}

void FrameComponent::renderOpenGL()
{
    frames_.fetch_add(1, std::memory_order_relaxed);
    layer_cache::begin_paint(); // issue #204: the layers made per paint
    paint_start_ms_ = real_ms(); // the components paint next, on this thread (paintOverChildren ends it)
    if (measuring_.load(std::memory_order_relaxed)) {
        const auto cached = text_cache::stats();
        paint_made0_ = cached.made;
        paint_layers0_ = layer_cache::stats();
        paint_make_ms0_ = cached.make_ms;
        paint_cycles0_ = thread_cycles(this_thread());
    }
    // The visuals first (issue #89): the components are drawn over them, and
    // the areas they leave transparent show the GL picture.
    visuals_->renderer().render(gl_, gl_width_.load(), gl_height_.load());
    paint_visuals_end_ms_ = real_ms(); // issue #204: the slowest paints say how long the visuals took
}

// ---------------------------------------------------------------------------
// HELP (issue #366, ADR 0402, 0405)

void FrameComponent::help_pressed(const juce::Component* target)
{
    if (target == nullptr) {
        return;
    }
    const auto in = [target](std::initializer_list<const juce::Component*> parts) {
        for (const auto* c : parts) {
            if (c == target || c->isParentOf(target)) {
                return true;
            }
        }
        return false;
    };
    // The top bar (the ? itself), the visuals and the panels over everything
    // leave it as it was.
    if (in({&sound_in_, &sound_picker_, &save_sound_, &get_voices_, &keymap_editor_})) {
        help_area_ = ui::HelpArea::sound;
    } else if (in({&tracks_row_, &midi_fx_row_, &midi_fx_row_.detail(), &scenes_})) {
        help_area_ = ui::HelpArea::view;
    } else if (in({&recent_, &clip_bar_, &clip_bar_.recent(), &track_fx_, &master_tab_, &modulators_, &chain_,
                   &export_panel_, &switcher_tiles_, &bottom_content_})) {
        help_area_ = ui::HelpArea::bottom;
    }
}

ui::HelpSituation FrameComponent::help_situation()
{
    ui::HelpSituation h;
    const auto now = situation();
    h.view = options_.view;
    h.tab = switcher_.shown();
    h.has_sound = now.has_sound;
    h.load_into = load_into_.has_value();
    h.sound_in = sound_in_.showing_sound_in();
    const auto& sounds = sound_in_.shape().sounds();
    h.speech = (sounds[0].present && sounds[0].is_speech()) || (sounds[1].present && sounds[1].is_speech());
    h.fullscreen = options_.fullscreen;
    h.area = help_area_;
    h.licence = licence_.is_open();
    h.mappings = mappings_.is_open();
    h.settings = settings_shown && settings_shown();
    h.export_panel = export_panel_.isVisible();
    h.hum = hum_panel_.is_open();
    h.keymap = keymap_editor_.is_open();
    h.sound_picker = sound_picker_.is_open() || save_sound_.is_open() || get_voices_.is_open();
    return h;
}

void FrameComponent::open_help()
{
    const auto topic = ui::help_topic(help_situation());
    const std::string url = ui::help_url(topic, engine::version()); // the running version's manual (ADR 0405)
    launch_url(url);
    post_message(juce::String(ui::help_message(topic)), ui::MessageKind::info);
}

void FrameComponent::show_help_message()
{
    // --demo-help-tap (issue #387): the bar as after a tap on ?, no browser.
    post_message(juce::String(ui::help_message(ui::help_topic(help_situation()))), ui::MessageKind::info);
}

void FrameComponent::launch_url(const std::string& url)
{
    if (open_url) {
        open_url(url);
        return;
    }
    in_shell([url] { (void)juce::URL(juce::String(url)).launchInDefaultBrowser(); });
}

void FrameComponent::in_shell(std::function<void()> fn)
{
    // The shell can take a moment to hand a link to the browser or a file to
    // the file manager: not on the message thread. On Windows the shell
    // wants COM on the thread that calls it.
    juce::Thread::launch([fn = std::move(fn)] {
#if defined(_WIN32)
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
#endif
        fn();
#if defined(_WIN32)
        if (SUCCEEDED(com)) {
            CoUninitialize();
        }
#endif
    });
}

// ---------------------------------------------------------------------------
// Help and feedback (issue #382, ADR 0408)

std::string FrameComponent::system_block() const
{
    ui::SystemInfo info = audio_info ? audio_info() : ui::SystemInfo{};
    info.app_version = std::string(engine::version());
    info.os = juce::SystemStats::getOperatingSystemName().toStdString();
    info.cpu_alarms = model_.state().cpu.monitor.alarms();
    return ui::system_block(info);
}

void FrameComponent::feedback(ui::FeedbackItem item)
{
    using ui::FeedbackItem;
    switch (item) {
    case FeedbackItem::manual:
        launch_url(ui::feedback_url(item, engine::version()));
        post_message("MANUAL", ui::MessageKind::info);
        return;
    case FeedbackItem::ask:
    case FeedbackItem::idea:
        launch_url(ui::feedback_url(item, engine::version()));
        post_message(item == FeedbackItem::ask ? "ASK A QUESTION: IN THE BROWSER" : "SUGGEST AN IDEA: IN THE BROWSER",
                     ui::MessageKind::info);
        return;
    case FeedbackItem::report_bug: {
        // The block on the clipboard first: the form opens with it to paste
        // (and filled in from the link where GitHub takes it).
        const std::string block = system_block();
        if (copy_text) {
            copy_text(block);
        } else {
            juce::SystemClipboard::copyTextToClipboard(juce::String::fromUTF8(block.c_str()));
        }
        const std::string url = ui::feedback_url(item, engine::version(), block);
        launch_url(url);
        post_message(juce::String(std::string(ui::report_bug_message(url))), ui::MessageKind::info);
        return;
    }
    case FeedbackItem::open_log: {
        const juce::File file = log_file ? log_file() : juce::File();
        if (file == juce::File()) {
            post_message("NO LOG FILE", ui::MessageKind::failure);
            return;
        }
        // The file itself, selected in its folder; the folder while none is written.
        const juce::File shown = file.existsAsFile() ? file : file.getParentDirectory();
        if (show_file) {
            show_file(shown);
        } else {
            in_shell([shown] { shown.revealToUser(); });
        }
        post_message("LOG FOLDER: IN THE FILE MANAGER", ui::MessageKind::info);
        return;
    }
    }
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
    if (sets_ != nullptr && sets_->prompt().isVisible()) {
        sets_->prompt().setBounds(getLocalBounds());
    }
}

void FrameComponent::make_room_for_bottom()
{
    // Issue #95: the row was raised (HEIGHT, a tap on the folded row). On a
    // short window in INSTRUMENT an open MIDI FX detail would fold it back
    // to 64, so the detail closes instead.
    if (midi_fx_row_.detail_open() && ui::raising_closes_detail(getHeight(), options_.view, bottom_.chosen())) {
        midi_fx_row_.close_detail();
    }
}

void FrameComponent::apply_layout()
{
    ui::FrameOptions o;
    o.width = getWidth();
    o.height = getHeight();
    gl_width_ = o.width;
    gl_height_ = o.height;
    // The VIS switch (0076): OFF gives the column the width.
    o.visuals = options_.visuals && visuals_->on();
    o.view = options_.view;
    o.midi_fx_detail = midi_fx_row_.detail_open();
    o.keymap_editor = keymap_editor_.is_open() && options_.view == ui::View::instrument; // issue #201
    // The room (issue #95): on a short window INSTRUMENT shows at most 220,
    // 64 with a MIDI FX detail open, and REC does not grow the row; with the
    // keymap editor open 64 there, 220 elsewhere (issue #201).
    bottom_.set_room(ui::bottom_limit(o.height, o.view, o.midi_fx_detail, o.keymap_editor), ui::rec_grows(o.height));
    o.bottom = bottom_.shown(); // the HEIGHT tile's, or 400 while REC (issue #85)
    layout_ = ui::layout_frame(o);
    clip_bar_.set_height(layout_.bottom);
    track_fx_.set_height(layout_.bottom);
    master_tab_.set_height(layout_.bottom);
    modulators_.set_height(layout_.bottom);
    chain_.set_height(layout_.bottom);

    place(top_bar_, layout_.top_bar);
    // MAPPINGS... (issue #181): everything under the bar.
    mappings_.setBounds(0, layout_.top_bar.bottom(), o.width, std::max(0, o.height - layout_.top_bar.bottom()));
    licence_.setBounds(mappings_.getBounds()); // LICENCE... (issue #210): the same
    // The VISUALS (issue #89): the side columns, or the whole window in
    // full-screen; the VIS strip ends left of PANIC.
    {
        const auto& panic = top_bar_.bar_layout()[ui::BarPart::panic];
        const int strip_right = panic.empty() ? o.width : panic.x - 2;
        visuals_->set_layout(to_juce(layout_.left_visuals), to_juce(layout_.right_visuals), options_.fullscreen,
                             getLocalBounds(), strip_right);
        if (visuals_->strip_open()) {
            visuals_->strip().toFront(false);
        }
        if (visuals_->picker_open()) {
            visuals_->picker().toFront(false);
        }
        if (mappings_.is_open()) {
            mappings_.toFront(false);
        }
        if (licence_.is_open()) {
            licence_.toFront(false);
        }
    }
    if (options_.fullscreen) {
        // Full-screen visuals (0070, 0076): the visuals and the bar's strip.
        for (auto* c : std::initializer_list<juce::Component*>{&tracks_row_,
                                                              &midi_fx_row_, &midi_fx_row_.detail(), &sound_in_, &recent_,
                                                              &clip_bar_, &clip_bar_.recent(), &track_fx_, &master_tab_, &modulators_, &scenes_, &chain_, &export_panel_,
                                                              &bottom_content_, &switcher_tiles_, &from_set_}) {
            c->setVisible(false);
        }
    } else {
        place(tracks_row_, layout_.tracks_row);
        place(midi_fx_row_, layout_.midi_fx_row);
        place(midi_fx_row_.detail(), layout_.midi_fx_detail);
        place(sound_in_, layout_.sound);
        sound_picker_.setBounds(to_juce(layout_.sound));
        if (sound_picker_.is_open()) {
            sound_picker_.toFront(false);
        }
        save_sound_.setBounds(to_juce(layout_.sound));
        if (save_sound_.is_open()) {
            save_sound_.toFront(false);
        }
        get_voices_.setBounds(to_juce(layout_.sound)); // issue #394
        if (get_voices_.is_open()) {
            get_voices_.toFront(false);
        }
        // The keymap editor (issue #201): the SOUND block, under the pickers.
        keymap_editor_.setBounds(to_juce(layout_.sound));
        keymap_editor_.setVisible(keymap_editor_.is_open() && !layout_.sound.empty());
        if (keymap_editor_.is_open()) {
            keymap_editor_.toFront(false);
            if (sound_picker_.is_open()) {
                sound_picker_.toFront(false);
            }
            if (save_sound_.is_open()) {
                save_sound_.toFront(false);
            }
            if (get_voices_.is_open()) {
                get_voices_.toFront(false);
            }
        }
        // FROM SET (issue #450, ADR 0474): SHAPE's place, over what opens there.
        from_set_.setBounds(to_juce(layout_.sound));
        from_set_.setVisible(from_set_.is_open() && !layout_.sound.empty());
        if (from_set_.isVisible()) {
            from_set_.toFront(false);
        }
        // SCENES (issue #88): the â–  row and the grid as one block.
        place(scenes_, layout_.stop_row.empty() ? ui::Rect{}
                                                : ui::Rect{layout_.stop_row.x, layout_.stop_row.y, layout_.stop_row.w,
                                                           layout_.scene_grid.bottom() - layout_.stop_row.y});
        place(bottom_content_, layout_.bottom_content);
        place(recent_, layout_.bottom_content);
        place(clip_bar_, layout_.bottom_content);
        place(track_fx_, layout_.bottom_content);
        place(master_tab_, layout_.bottom_content);
        place(modulators_, layout_.bottom_content);
        place(chain_, layout_.bottom_content);
        // EXPORT (issue #160, 0074): opens upward from the chain, over what is
        // above it; nothing under it moves.
        {
            const auto& b = layout_.bottom_content;
            const int top = layout_.tracks_row.empty() ? layout_.column.y : layout_.tracks_row.y;
            const int h = std::min(ui::export_panel::height, std::max(0, layout_.bottom_row.y - top));
            export_panel_.setBounds(b.x, layout_.bottom_row.y - h, b.w, h);
        }
        place(switcher_tiles_, layout_.switcher);
        hum_panel_.setBounds(to_juce(ui::hum_panel_bounds(layout_, o.height))); // issue #356
        // RECENT CLIPS (issue #85, 0056): opens upward from the bottom row
        // over the column; nothing under it moves.
        {
            const auto& col = layout_.column;
            const int top = layout_.tracks_row.empty() ? col.y : layout_.tracks_row.y;
            const int h = std::min(layout_.bottom_row.y - top, 56 * 8);
            clip_bar_.recent().setBounds(col.x, layout_.bottom_row.y - h, col.w, h);
        }
        force_bottom_ = true; // update_blocks shows one of the two
    }
    update_blocks(~0u, now_ms());
    if (hum_panel_.is_open()) {
        raise_hum(); // issue #356: hidden in the full-screen visuals
    }
}

void FrameComponent::paint(juce::Graphics& g)
{
    if (!options_.opengl) {
        paint_start_ms_ = real_ms(); // with OpenGL: renderOpenGL(), before the components paint
        layer_cache::begin_paint();
        if (measuring_.load(std::memory_order_relaxed)) {
            const auto cached = text_cache::stats();
            paint_made0_ = cached.made;
            paint_layers0_ = layer_cache::stats();
            paint_make_ms0_ = cached.make_ms;
            paint_cycles0_ = thread_cycles(this_thread());
        }
    }
    if (gl_visuals_ && visuals_->on()) {
        // The GL renderer draws the visuals under the components (issue #89):
        // their areas stay transparent here.
        if (options_.fullscreen) {
            return;
        }
        g.excludeClipRegion(to_juce(layout_.left_visuals));
        g.excludeClipRegion(to_juce(layout_.right_visuals));
    }
    if (!probes_.empty()) {
        probe_last_ms_ = paint_start_ms_;
        probe_mark(this);
    }
    g.fillAll(theme::background); // under the blocks (the frame has no gutters, 0048 as amended)
}

void FrameComponent::paintOverChildren(juce::Graphics& g)
{
    if (drop_set_) {
        // Issue #342: a drop holding a set is over the frame; inverted, as a
        // track's DROP TO LOAD.
        const auto r = drop_set_banner();
        g.setColour(theme::lavender);
        g.fillRect(r);
        g.setColour(theme::background);
        g.setFont(theme::font(24.0f));
        g.drawText(juce::String(std::string(ui::drop_set_text)), r.reduced(12, 0), juce::Justification::centred, true);
    }
    if (!probes_.empty()) {
        // The top child when it has no probe above it (an overlay moved to the front).
        auto* top = getNumChildComponents() > 0 ? getChildComponent(getNumChildComponents() - 1) : nullptr;
        probe_mark(dynamic_cast<PaintProbe*>(top) != nullptr ? nullptr : top);
        ++probe_paints_;
    }
    const double ms = real_ms() - paint_start_ms_;
    paints_.fetch_add(1, std::memory_order_relaxed);
    paint_ms_total_.store(paint_ms_total_.load(std::memory_order_relaxed) + ms, std::memory_order_relaxed);
    if (ms > paint_ms_max_.load(std::memory_order_relaxed)) {
        paint_ms_max_.store(ms, std::memory_order_relaxed);
    }
    if (measuring_.load(std::memory_order_relaxed)) { // issue #150: the slowest paints and their text-cache misses
        const auto cached = text_cache::stats();
        const SlowPaint p{ms, cached.made - paint_made0_, cached.make_ms - paint_make_ms0_,
                          thread_cycles(this_thread()) - paint_cycles0_,
                          options_.opengl ? paint_visuals_end_ms_ - paint_start_ms_ : 0.0,
                          layer_cache::stats().made - paint_layers0_.made, layer_cache::stats().drawn - paint_layers0_.drawn,
                          layer_cache::stats().direct - paint_layers0_.direct};
        const std::lock_guard lock(slow_mutex_);
        auto least = std::min_element(slow_.begin(), slow_.end(), [](const auto& a, const auto& b) { return a.ms < b.ms; });
        if (p.ms > least->ms) {
            *least = p;
        }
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
    // Alt+Enter: the full-screen window (issue #99), before every other key.
    if (window_placement::is_fullscreen_key(key)) {
        if (on_toggle_fullscreen_window) {
            on_toggle_fullscreen_window();
        }
        return true;
    }
    // Alt+F4 is the window's (issue #374): the OS closes it, through the unsaved box.
    if (window_placement::is_window_key(key)) {
        return false;
    }
    // HUM TO CLIP's preview (issue #356): Esc closes it, nothing is written.
    // FROM SET (issue #450): Esc answers TRACK OVER's ✕, else closes it.
    if (key.getKeyCode() == juce::KeyPress::escapeKey && from_set_.isVisible() && from_set_.escape()) {
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::escapeKey && !top_bar_.learn().on() && hum_panel_.isVisible()) {
        hum_panel_.close();
        return true;
    }
    // SETS (issue #140): Ctrl+N / O / S / Shift+S, wherever the frame has the keys.
    if (ui::set_shortcut(key.getKeyCode(), shortcut_down(mods), mods.isShiftDown(), mods.isAltDown())) {
        return top_bar_.key_pressed(key);
    }
    // Set-wide UNDO / REDO (issue #451, ADR 0477): Ctrl+Z / Ctrl+Y (Cmd on a
    // Mac) undo and redo the set's last step, unless a part that keeps its
    // own Ctrl+Z (SCENES, the SONG CHAIN) changed since that step
    // (SetHistory::owns_undo): then its old route below answers, as before,
    // until its area moves to the set's stack (#460). The CLIP BAR's clips
    // are the set's steps (#459).
    if (shortcut_down(mods) && !mods.isShiftDown() && !mods.isAltDown()) {
        const int code = key.getKeyCode();
        if ((code == 'Z' || code == 'z') && set_undo(false)) {
            return true;
        }
        if ((code == 'Y' || code == 'y') && set_undo(true)) {
            return true;
        }
    }
    // Esc ends assign mode first (issue #125).
    if (key.getKeyCode() == juce::KeyPress::escapeKey && assign_->active()) {
        assign_->end();
        return true;
    }
    // The TRACKS row's keys (1-8, [ ], Ctrl+T / D / R / M / arrows / Del, and
    // Esc / Enter while its edit strip is open); Esc leaves MIDI learn first.
    // Shift+1-8 (ADR 0406): in SCENES the scenes shown (ScenesComponent);
    // elsewhere they go on to the keyboard source, whose key:Shift+1 .. 8
    // the default mapping binds to scenes 1-8 of the set's order.
    const bool learn_esc = key.getKeyCode() == juce::KeyPress::escapeKey && top_bar_.learn().on();
    // VISUALS (issue #89): Shift+F11 opens or closes the VIS strip; Esc closes
    // its picker, then the strip (before learn, full-screen and PANIC).
    if (key.getKeyCode() == juce::KeyPress::F11Key && mods.isShiftDown()) {
        visuals_->open_strip(!visuals_->strip_open());
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::escapeKey && !learn_esc && visuals_->escape()) {
        return true;
    }
    // TRACK FX (issue #230): Esc ends a pick.
    if (key.getKeyCode() == juce::KeyPress::escapeKey && !learn_esc && track_fx_.isShowing() && track_fx_.escape()) {
        return true;
    }
    // TRACK FX (issue #231, ADR 0268): Ctrl+C / Ctrl+V copy and paste the
    // picked slot, while one is picked.
    if (shortcut_down(mods) && !mods.isShiftDown() && !mods.isAltDown() && track_fx_.isShowing()) {
        const int code = key.getKeyCode();
        if ((code == 'C' || code == 'c' || code == 'V' || code == 'v') &&
            track_fx_.key_copy_paste(code == 'V' || code == 'v')) {
            return true;
        }
    }
    // The keymap editor (issue #201): Esc goes back to SHAPE.
    if (!learn_esc && keymap_editor_.isVisible() && keymap_editor_.key_pressed(key)) {
        return true;
    }
    // SCENES (issue #88): Shift+1-8, P, Ctrl+. / I / D / R / Z / Y, PageUp /
    // PageDown and the strip's Esc / Enter, before the TRACKS row's.
    // Ctrl+Z / Ctrl+Y on the SONG CHAIN when it was touched last (issue #147:
    // ui::ScenesUndoFocus); once per press.
    if (options_.view == ui::View::scenes && !options_.fullscreen && shortcut_down(mods) && !mods.isShiftDown() &&
        !mods.isAltDown() && undo_focus_.target() == ui::UndoSide::chain) {
        const int code = key.getKeyCode();
        if (code == 'Z' || code == 'z' || code == 'Y' || code == 'y') {
            if (chain_undo_key_ != code) {
                chain_undo_key_ = code;
                (void)chain_.undo(code == 'Y' || code == 'y');
            }
            return true;
        }
    }
    if (!learn_esc && options_.view == ui::View::scenes && !options_.fullscreen && scenes_.key_pressed(key)) {
        return true;
    }
    if (!learn_esc && tracks_row_.key_pressed(key)) {
        return true;
    }
    // The CLIP BAR (issue #85): Esc closes RECENT CLIPS (Ctrl+Z / Ctrl+Y are
    // the set's, above; issue #459).
    if (clip_bar_.isVisible()) {
        if (!learn_esc && key.getKeyCode() == juce::KeyPress::escapeKey && clip_bar_.recent_open()) {
            clip_bar_.open_recent(false);
            return true;
        }
        if (clip_bar_.key_pressed(key)) {
            return true;
        }
    }
    if (command_key_down(mods) || mods.isAltDown()) {
        return top_bar_.key_pressed(key); // Ctrl+L learn, Ctrl+S (Cmd on a Mac)
    }
    for (std::size_t i = 0; i < tab_keys.size(); ++i) {
        if (key.getKeyCode() == tab_keys[i]) {
            switcher_.press(static_cast<ui::Tab>(i), now_ms());
            help_area_ = ui::HelpArea::bottom; // HELP: the tab chosen is what you look at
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
    if (chain_undo_key_ != 0 && !juce::KeyPress::isKeyCurrentlyDown(chain_undo_key_)) {
        chain_undo_key_ = 0;
    }
    top_bar_.key_state_changed();
    tracks_row_.key_state_changed();
    scenes_.key_state_changed();
    return false; // the keyboard source sees every key change too
}

void FrameComponent::tab_press(ui::Tab tab, bool pressed, ui::Source source)
{
    const double now = now_ms();
    if (pressed) {
        help_area_ = ui::HelpArea::bottom; // HELP: the tab chosen is what you look at
        switcher_.press(tab, now, source);
    } else {
        switcher_.release(tab, now);
    }
    update_blocks(~0u, now);
}

void FrameComponent::check_tab_release(double now)
{
    // Only a key's press: a click's ends on the mouse-up, a MIDI one's on its release.
    if (const auto held = switcher_.held(); held && switcher_.held_by() == ui::Source::key) {
        if (!juce::KeyPress::isKeyCurrentlyDown(tab_keys[static_cast<std::size_t>(*held)])) {
            switcher_.release(*held, now);
            update_blocks(~0u, now);
        }
    }
}

void FrameComponent::timerCallback()
{
    if (real_ms() - last_tick_ms_ >= 100.0) {
        tick();
    }
}

void FrameComponent::tick()
{
    const double start = now_ms();
    const double tick_t0 = real_ms(); // the tick's own timing: the real clock
    last_tick_ms_ = tick_t0;
    const auto dirty = model_.update(start);
    show_undo_landed(); // issue #451
    if (on_tick) {
        on_tick(start);
    }
    check_tab_release(start);
    if (inputs_ != nullptr) {
        auto keys = ui::keys_view(inputs_->mapper());
        // The MIDI FX row's IN -> OUT: the notes held at the chain's input
        // (the KEYS are before MIDI FX); the demo keeps its own.
        if (!options_.demo_midi_fx) {
            std::vector<std::uint8_t> held;
            held.reserve(keys.chips.size());
            for (const auto& chip : keys.chips) {
                held.push_back(chip.note);
            }
            midi_fx_row_.set_keys(std::move(held));
        }
        top_bar_.set_keys(std::move(keys)); // KEYS (0071)
    }
    if (sets_ != nullptr) { // issue #140: the set thread, an open's steps, the name and the dot
        sets_->tick(start);
        show_set_name();
    }
    top_bar_.tick(dirty, start);
    mappings_.tick(start); // issue #181: the two-step arms, the lit row
    if ((options_.licence || !options_.demo_about.empty()) && !demo_licence_opened_ && isShowing()) {
        demo_licence_opened_ = true;
        // debug: --demo-licence (issue #210) on AGPLv3, --demo-about (issue #401) on its tab.
        auto tab = options_.licence ? ui::LicenceTab::agpl : ui::LicenceTab::about;
        constexpr std::array<std::string_view, ui::licence_tab_count> names{"about", "voices", "notices", "content",
                                                                             "agpl"};
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (options_.demo_about == names[i]) {
                tab = static_cast<ui::LicenceTab>(i);
            }
        }
        open_about(tab);
    }
    if (!options_.demo_menu.empty() && !demo_menu_opened_ && isShowing()) {
        demo_menu_opened_ = true;
        // debug: --demo-menu (issue #382): inside the frame, so a snapshot shows it.
        top_bar_.show_menu_picture(options_.demo_menu == "help", *this);
    }
    if (options_.demo_recover && !demo_recover_shown_ && isShowing()) {
        demo_recover_shown_ = true;
        // debug: --demo-recover (issue #388): the offer alone; the session
        // has none, so RECOVER and DISCARD do nothing.
        top_bar_.show_offer(juce::String(ui::demo_settings::recover_offer()), true);
    }
    sound_picker_.tick(start, !layout_.sound.empty() && !options_.fullscreen); // issue #182
    save_sound_.tick(!layout_.sound.empty() && !options_.fullscreen);           // issue #194
    get_voices_.tick(!layout_.sound.empty() && !options_.fullscreen);           // issue #394
    tracks_row_.tick(dirty, start);
    // SOUND IN acts on the selected track: its number, name and colour are the row's.
    {
        const auto sel = model_.state().selected;
        const auto& list = tracks_row_.track_list();
        if (const auto pos = list.position_of(sel)) {
            midi_fx_row_.set_colour(theme::track_colour(list.colour_at(*pos))); // 0059: the track's colour
            sound_in_.set_track_label(juce::String(ui::track_number(*pos)), juce::String(list.name(*pos)),
                                      theme::track_colour(list.colour_at(*pos)));
        }
        if (options_.demo_sound_in) {
            ui::demo_sound_in(sound_in_.sound_in(), sel, *options_.demo_sound_in, start);
            sound_in_.set_drop(options_.demo_sound_in->drop);
            tracks_row_.set_drop_track(options_.demo_sound_in->drop ? std::optional<std::size_t>(sel) : std::nullopt);
        }
    }
    midi_fx_row_.tick(dirty, start);
    // The CLIP BAR (issue #85): in the selected track's colour; + ROW takes
    // the next key held; the bottom row grows to 400 while REC is armed or
    // recording and folds back a bar after (0056).
    {
        const auto& s = model_.state();
        const auto sel = s.selected;
        if (const auto pos = tracks_row_.track_list().position_of(sel)) {
            clip_bar_.set_colour(theme::track_colour(tracks_row_.track_list().colour_at(*pos)));
        }
        if (inputs_ != nullptr) {
            std::vector<std::uint8_t> held;
            for (const auto& chip : ui::keys_view(inputs_->mapper()).chips) {
                held.push_back(chip.note);
            }
            clip_bar_.set_keys(std::move(held));
        }
        if (demo_clip_at_ms_ >= 0.0 && start >= demo_clip_at_ms_ && options_.demo_clip_bar) {
            demo_clip_at_ms_ = -1.0;
            clip_bar_.show_demo(*options_.demo_clip_bar);
        }
        const auto& t = s.tracks[sel % ui::max_tracks];
        const auto before = bottom_.shown();
        bottom_.update(situation_.has_sound && (t.rec_armed || t.recording),
                       ui::grid_beat_key(s.transport), ui::grid_beat_key_bar); // a bar in either meter (ADR 0323)
        if (bottom_.shown() != before) {
            apply_layout();
        }
        if (clip_bar_.isVisible()) {
            clip_bar_.tick(dirty, start);
        }
    }
    // TRACK FX (issue #86): in the selected track's colour, numbered as the row.
    {
        const auto sel = model_.state().selected;
        const auto& list = tracks_row_.track_list();
        if (const auto pos = list.position_of(sel)) {
            track_fx_.set_colour(theme::track_colour(list.colour_at(*pos)));
        }
        track_fx_.set_track_label(track_label(sel));
        track_fx_.set_assigning(assign_->active()); // issue #230: no pick while assigning
        track_fx_.tick(dirty, start);
        master_tab_.tick(dirty, start); // MASTER (issue #87)
        modulators_.tick(dirty, start); // MODULATORS (issue #120)
    }
    // SCENES (issue #88); the demo's scroll, PUT or strip once laid out.
    if (scenes_.isVisible()) {
        if (options_.demo_scenes && !demo_scenes_shown_) {
            demo_scenes_shown_ = true;
            scenes_.show_demo(*options_.demo_scenes, demo_scenes_setup_);
            if (options_.demo_scenes->scroll_cells > 0) {
                tracks_row_.scroll_to(static_cast<std::size_t>(options_.demo_scenes->scroll_cells));
            }
        }
        scenes_.tick(dirty, start);
    }
    // The SONG CHAIN (issue #146); the demo's hand scroll once laid out.
    if (chain_.isVisible()) {
        chain_.tick(dirty, start);
        if (options_.demo_chain && !demo_chain_shown_) {
            demo_chain_shown_ = true;
            chain_.show_demo(*options_.demo_chain);
        }
    }
    // EXPORT (issue #160): the job is polled whether the panel shows or not.
    export_panel_.tick(start);
    {
        const auto p = export_panel_.progress();
        chain_.set_export_look(export_open_, export_panel_.running(), ui::export_fill(p));
    }
    if (!options_.demo_export.empty() && chain_.isVisible()) {
        if (!demo_export_started_) {
            demo_export_started_ = true;
            set_export_open(true);
        }
        if (options_.demo_export == "render" && !export_panel_.running()) {
            (void)export_panel_.render(); // again when one ends: a render runs throughout
        }
    }
    if (!(options_.demo_shape && options_.demo_shape->speech_making)) { // the demo shows them being made
        speech_work_.update(
            start, [this] { return model_.missing_speech(); },
            [this](const engine::SpeechRequest& q, const std::shared_ptr<const engine::SpeechAudio>& s) { model_.add_speech(q, s); });
    }
    sound_in_.tick(dirty, start);
    // HUM TO CLIP's preview (issue #356): KEEP's track is the selected one.
    {
        const auto sel = model_.state().selected;
        const auto& list = tracks_row_.track_list();
        if (const auto pos = list.position_of(sel)) {
            const auto& custom = list.custom_name(sel);
            hum_panel_.set_destination(track_label(sel) + (custom.empty() ? juce::String() : " " + juce::String(juce::CharPointer_UTF8(custom.c_str()))),
                                       theme::track_colour(list.colour_at(*pos)));
        }
        if (options_.demo_hum && !demo_hum_opened_ && isShowing()) {
            demo_hum_opened_ = true;
            if (options_.demo_hum->state != ui::HumDemo::State::track) {
                hum_panel_.set_choices(ui::demo_hum_choices(*options_.demo_hum));
            }
            hum_panel_.hold_finding(options_.demo_hum->state == ui::HumDemo::State::finding);
            if (options_.demo_hum->state == ui::HumDemo::State::track) {
                hum_panel_.open_track_sound();
            } else if (options_.demo_hum->state == ui::HumDemo::State::sing) {
                hum_panel_.open_sing();
            } else if (const auto phase = ui::hum_demo_phase(*options_.demo_hum)) {
                hum_panel_.demo_sing(ui::demo_sing_view(*phase));
            } else {
                open_hum(ui::demo_hum_source(*options_.demo_hum)); // debug: --demo-hum
            }
        }
        hum_panel_.tick();
        if (hum_panel_.isVisible()) { // a clip list opened meanwhile goes over it
            for (juce::Component* c : {static_cast<juce::Component*>(&clip_bar_.recent()),
                                       static_cast<juce::Component*>(&scenes_.clip_list())}) {
                if (c->isVisible() && getIndexOfChildComponent(c) < getIndexOfChildComponent(&hum_panel_)) {
                    c->toFront(false);
                }
            }
        }
    }
    // FROM SET (issue #450): INTO and the preview; the demo once shown.
    {
        if (!options_.demo_from_set.empty() && !demo_from_set_opened_ && isShowing()) {
            demo_from_set_opened_ = true;
            show_from_set_demo();
        }
        if (demo_from_set_playing_ && demo_from_set_playing_->clip) {
            demo_from_set_playing_->position = std::fmod(start / 4000.0, 1.0); // a 4 s loop, for the look
        }
        from_set_.tick();
    }
    // The keymap editor (issue #201): the played keys, then its frame.
    {
        if (inputs_ != nullptr && keymap_editor_.is_open()) {
            keymap_editor_.set_keys(ui::keys_view(inputs_->mapper()));
        }
        const auto sel = model_.state().selected;
        if (const auto pos = tracks_row_.track_list().position_of(sel)) {
            keymap_editor_.set_track_label(juce::String(tracks_row_.track_list().name(*pos)));
        }
        const bool was_open = keymap_editor_.is_open();
        keymap_editor_.tick(dirty, start);
        if (options_.demo_keymap_drag) {
            keymap_editor_.demo_drag(start); // issue #202
        }
        // --demo-keymap: open once the demo keymap is on the track.
        if (options_.demo_keymap && !demo_keymap_opened_ && !was_open && model_.shape().has_zone &&
            ui::edited_keymap(model_.shape().zone, engine::SoundSlot::a) != nullptr) {
            demo_keymap_opened_ = true;
            open_keymap_editor(engine::SoundSlot::a);
        }
    }
    poll_recent();
    recent_.tick(start, juce::Time::currentTimeMillis());
    // VISUALS (issue #89): the lanes are the TRACKS row's tracks, in its order.
    {
        if (options_.opengl && !gl_visuals_ && visuals_->renderer().ready()) {
            gl_visuals_ = true; // the shader is in: the areas go transparent
            visuals_->set_gl_ready(true);
            repaint();
        }
        std::vector<VisualsController::Lane> lanes;
        const auto& list = tracks_row_.track_list();
        const std::size_t count =
            options_.demo_visuals ? std::max(static_cast<std::size_t>(options_.demo_visuals->tracks), list.count())
                                  : list.count();
        for (std::size_t pos = 0; pos < count && pos < ui::max_tracks; ++pos) {
            VisualsController::Lane l;
            if (pos < list.count()) {
                l.engine = list.engine_track(pos);
                l.colour = list.colour_at(pos);
                // The words name a track by its number; a name only when given.
                l.name = list.renamed(l.engine) ? list.name(pos) : std::string();
            } else { // the demo's tracks
                l.engine = pos;
                l.colour = static_cast<std::uint8_t>(pos % 8);
                l.name = std::array<const char*, 6>{"DRUMS", "BASS", "CHOP", "VOX", "PAD", "LEAD"}[pos % 6];
            }
            l.number = static_cast<int>(pos) + 1;
            lanes.push_back(std::move(l));
        }
        const ui::KeysView keys = inputs_ != nullptr ? ui::keys_view(inputs_->mapper()) : ui::KeysView{};
        visuals_->tick(start, keys, lanes);
    }
    free_knob_->tick(start); // issue #131: a gone target cleared, the KNOB tag
    update_blocks(dirty, start);
    // Issue #236: the focus follows the panels (cleared when its panel went),
    // the frame and the K tags; the knobs' order into the mapping.
    if (options_.demo_panel_knobs && !panel_knobs_->focus_model().has_focus()) {
        panel_knobs_->focus(*options_.demo_panel_knobs, start);
    }
    panel_knobs_->tick(start);
    save_knob_order();
    // Issue #126: the brackets on the targets on screen (~30 Hz; at once when
    // the bank changed).
    brackets_->tick(start, (dirty & ui::dirty_modulators) != 0);
    // Assign mode (issue #125): MIDI learn ends it; the outlines follow
    // what is on screen.
    if (assign_->active() && (top_bar_.learn().on() || options_.fullscreen)) {
        assign_->end();
    }
    assign_->tick();
    if (force_full_repaint_) {
        repaint();
    }
    // Issue #150: the strings the paints noted for the next step or bar are
    // made here, a few a tick, so the bar line's paint finds them cached.
    (void)text_cache::warm(warm_per_tick);

    if (measure_ == nullptr) {
        return;
    }
    auto& m = *measure_;
    const double end = real_ms();
    ++m.ticks;
    m.tick_total_ms += end - tick_t0;
    m.tick_max_ms = std::max(m.tick_max_ms, end - tick_t0);
    if (end - m.start_ms < m.seconds * 1000.0) {
        return;
    }
    const double wall_ms = end - m.start_ms;
    const auto frames = frames_.load(std::memory_order_relaxed) - m.frames0;
    const auto cycles = thread_cycles(gl_thread_.load()) - m.cycles0;
    const double cycles_per_ms = static_cast<double>(cycle_clock() - m.tsc0) / wall_ms;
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
    if (text_cache::enabled()) { // issue #93
        const auto cached = text_cache::stats();
        line << "; text cache " << static_cast<juce::int64>(cached.entries) << " strings, "
             << static_cast<juce::int64>(cached.made) << " made (" << static_cast<juce::int64>(cached.warmed)
             << " warmed ahead), " << static_cast<juce::int64>(cached.drawn) << " drawn";
    }
    if (layer_cache::enabled()) { // issue #204
        const auto layers = layer_cache::stats();
        line << "; layers " << static_cast<juce::int64>(layers.made) << " made in " << juce::String(layers.make_ms, 1)
             << " ms, " << static_cast<juce::int64>(layers.drawn) << " drawn, " << static_cast<juce::int64>(layers.direct)
             << " painted directly";
    }
    if (m.report) {
        m.report(line);
        m.report("  " + visuals_->stats()); // issue #89
        juce::String slow = "  slowest paints:";
        {
            const std::lock_guard lock(slow_mutex_);
            auto sorted = slow_;
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.ms > b.ms; });
            for (const auto& p : sorted) {
                slow << " " << juce::String(p.ms, 3) << " ms (CPU "
                     << juce::String(static_cast<double>(p.cycles) / cycles_per_ms, 3) << " ms, "
                     << static_cast<juce::int64>(p.made) << " strings made in " << juce::String(p.make_ms, 3) << " ms, visuals "
                     << juce::String(p.visuals_ms, 3) << " ms, layers " << static_cast<juce::int64>(p.layers_made) << " made "
                     << static_cast<juce::int64>(p.layers_drawn) << " drawn " << static_cast<juce::int64>(p.layers_direct) << " direct)";
            }
            slow_ = {};
        }
        m.report(slow);
        if (const auto blocks = probe_report(); blocks.isNotEmpty()) { // --measure-components (issue #204)
            m.report(blocks);
        }
    }
    if (m.phase == 0) {
        m.phase = 1;
        force_full_repaint_ = true;
        m.ticks = 0;
        m.tick_total_ms = 0.0;
        m.tick_max_ms = 0.0;
        m.start_ms = real_ms();
        m.frames0 = frames_.load(std::memory_order_relaxed);
        m.cycles0 = thread_cycles(gl_thread_.load());
        m.tsc0 = cycle_clock();
        m.paints0 = paints_.load(std::memory_order_relaxed);
        m.paint_total0 = paint_ms_total_.load(std::memory_order_relaxed);
        paint_ms_max_.store(0.0, std::memory_order_relaxed);
    } else {
        force_full_repaint_ = false;
        measuring_.store(false, std::memory_order_relaxed);
        measure_.reset();
    }
}

void FrameComponent::measure_frames(double seconds, std::function<void(const juce::String&)> report)
{
    if (options_.measure_components && probes_.empty()) {
        add_probes(); // issue #204: now, when the blocks have their parts
    }
    measure_ = std::make_unique<Measure>();
    auto& m = *measure_;
    m.seconds = seconds;
    m.report = std::move(report);
    m.start_ms = real_ms();
    m.frames0 = frames_.load(std::memory_order_relaxed);
    m.cycles0 = thread_cycles(gl_thread_.load());
    m.tsc0 = cycle_clock();
    m.paints0 = paints_.load(std::memory_order_relaxed);
    m.paint_total0 = paint_ms_total_.load(std::memory_order_relaxed);
    paint_ms_max_.store(0.0, std::memory_order_relaxed);
    {
        const std::lock_guard lock(slow_mutex_);
        slow_ = {};
    }
    measuring_.store(true, std::memory_order_relaxed);
}

bool FrameComponent::save_snapshot(const juce::File& file)
{
    // The software renderer: it rasterises text as the OpenGL renderer does
    // (JUCE's edge tables), where the native one (Direct2D) does not (#93).
    // The visuals through their CPU path (the same maths as the shader, issue
    // #89); with OpenGL the GL picture is read back too, into <name>-gl.png.
    visuals_->begin_cpu_snapshot();
    const juce::Image image = createComponentSnapshot(getLocalBounds(), true, 1.0f, juce::SoftwareImageType());
    visuals_->end_cpu_snapshot();
    (void)file.getParentDirectory().createDirectory();
    (void)file.deleteFile();
    bool ok = false;
    {
        juce::FileOutputStream out(file);
        juce::PNGImageFormat png;
        ok = out.openedOk() && png.writeImageToStream(image, out);
    }
    if (gl_visuals_) {
        visuals_->renderer().request_capture();
        gl_.triggerRepaint();
        const auto gl_file = file.getSiblingFile(file.getFileNameWithoutExtension() + "-gl.png");
        juce::Timer::callAfterDelay(300, [safe = juce::Component::SafePointer<FrameComponent>(this), gl_file] {
            if (safe == nullptr) {
                return;
            }
            if (auto captured = safe->visuals_->renderer().take_capture()) {
                (void)gl_file.deleteFile();
                juce::FileOutputStream out(gl_file);
                juce::PNGImageFormat png;
                (void)png.writeImageToStream(*captured, out);
            }
        });
    }
    return ok;
}

juce::String FrameComponent::save_gl_snapshot(const juce::File& file)
{
    // Issue #204: the components through the OpenGL renderer (what the window
    // shows, without the GL visuals under them), read back: once with the
    // parts' layers made and drawn, once with every part painted directly
    // (<name>-direct.png), and how much the two differ.
    if (!options_.opengl || !gl_.isAttached()) {
        return {};
    }
    juce::Image layered;
    juce::Image direct;
    layer_cache::Stats drawn;
    gl_.executeOnGLThread(
        [this, &layered, &direct, &drawn](juce::OpenGLContext&) {
            const auto shot = [this] {
                layer_cache::begin_paint();
                const juce::Image image = createComponentSnapshot(getLocalBounds(), true, 1.0f, juce::OpenGLImageType());
                juce::Image out(juce::Image::ARGB, image.getWidth(), image.getHeight(), true, juce::SoftwareImageType());
                const juce::Image::BitmapData src(image, juce::Image::BitmapData::readOnly);
                const juce::Image::BitmapData dst(out, juce::Image::BitmapData::writeOnly);
                for (int y = 0; y < image.getHeight(); ++y) {
                    for (int x = 0; x < image.getWidth(); ++x) {
                        dst.setPixelColour(x, y, src.getPixelColour(x, y));
                    }
                }
                return out;
            };
            // Paints enough for every settled part to make its layer.
            for (int i = 0; i < 40; ++i) {
                (void)shot();
            }
            const bool was_on = layer_cache::enabled();
            layer_cache::set_enabled(false);
            direct = shot();
            layer_cache::set_enabled(was_on);
            const auto before = layer_cache::stats();
            layered = shot();
            drawn = layer_cache::stats();
            drawn.made -= before.made;
            drawn.drawn -= before.drawn;
            drawn.direct -= before.direct;
        },
        true);
    if (layered.isNull() || direct.isNull()) {
        return {};
    }
    int differ = 0;
    int worst = 0;
    juce::Rectangle<int> where;
    for (int y = 0; y < layered.getHeight(); ++y) {
        for (int x = 0; x < layered.getWidth(); ++x) {
            const auto a = layered.getPixelAt(x, y);
            const auto b = direct.getPixelAt(x, y);
            if (a.getARGB() != b.getARGB()) {
                ++differ;
                worst = std::max({worst, std::abs(a.getRed() - b.getRed()), std::abs(a.getGreen() - b.getGreen()),
                                  std::abs(a.getBlue() - b.getBlue()), std::abs(a.getAlpha() - b.getAlpha())});
                where = where.isEmpty() ? juce::Rectangle<int>(x, y, 1, 1) : where.getUnion({x, y, 1, 1});
            }
        }
    }
    const auto write = [](const juce::Image& image, const juce::File& to) {
        (void)to.getParentDirectory().createDirectory();
        (void)to.deleteFile();
        juce::FileOutputStream out(to);
        juce::PNGImageFormat png;
        return out.openedOk() && png.writeImageToStream(image, out);
    };
    if (!write(layered, file) || !write(direct, file.getSiblingFile(file.getFileNameWithoutExtension() + "-direct.png"))) {
        return {};
    }
    juce::String s;
    s << file.getFullPathName() << " (" << static_cast<juce::int64>(drawn.drawn) << " parts drawn from their layers, "
      << static_cast<juce::int64>(drawn.direct) << " painted directly); against every part painted directly: " << differ
      << " pixels differ";
    if (differ > 0) {
        s << ", by at most " << worst << " levels, within " << where.toString();
    }
    return s;
}

void FrameComponent::capture_frames(CaptureSpec spec, std::function<void(const juce::String&, bool)> done)
{
    if (capture_ != nullptr || !options_.opengl) {
        if (done) {
            done(capture_ != nullptr ? "capture: one is already running"
                                     : "capture: needs OpenGL (the visuals' GL picture is read back), not --no-opengl",
                 false);
        }
        return;
    }
    // Issue #205: from now on the UI clock is the capture's, from the real
    // time now in steps of 1 / fps; the demo's start times (taken from the
    // real clock) stay before it.
    const double t0 = ui_clock::now_ms();
    capture_clock_ms_ = t0;
    ui_clock::set([this] { return capture_clock_ms_; });
    FrameCapture::Hooks hooks;
    hooks.show = [this](double ms) {
        capture_clock_ms_ = ms;
        tick(); // the model, the demo and the visuals' scene at this time
        (void)visuals_->renderer().take_capture(); // none left from an earlier ask
        visuals_->renderer().request_capture(visuals_->renderer().scene_serial());
        gl_.triggerRepaint();
    };
    hooks.take = [this] { return capture_take(); };
    capture_ = std::make_unique<FrameCapture>(
        std::move(spec), t0, std::move(hooks),
        [this, done = std::move(done)](const juce::String& text, bool ok) {
            ui_clock::set({});
            // Not destroyed in its own timer callback: after it returns.
            juce::MessageManager::callAsync([safe = juce::Component::SafePointer<FrameComponent>(this)] {
                if (safe != nullptr) {
                    safe->capture_.reset();
                }
            });
            if (done) {
                done(text, ok);
            }
        });
    capture_->start();
}

std::optional<juce::Image> FrameComponent::capture_take()
{
    auto image = visuals_->renderer().take_capture();
    if (!image) {
        return std::nullopt;
    }
    // The read-back is in physical pixels: the frame's size in logical ones.
    if (image->getWidth() != getWidth() || image->getHeight() != getHeight()) {
        return image->rescaled(getWidth(), getHeight(), juce::Graphics::highResamplingQuality);
    }
    return image;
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

    // CONTEXT on an empty track is RECENT SOUNDS (0048, issue #81): the list
    // in place of the placeholder.
    // LOAD INTO A / B (issue #83, #102): also on a track with a sound.
    if (load_into_ && *load_into_ != model_.state().selected) {
        end_load_into(); // another track: LOAD INTO is over
    }
    const bool recent = !options_.fullscreen && switcher_.shown() == ui::Tab::context &&
                        situation_.view == ui::View::instrument && (!situation_.has_sound || load_into_);
    // On a track with a sound CONTEXT is the CLIP BAR (0048, 0056; issue #85).
    const bool clip = !options_.fullscreen && switcher_.shown() == ui::Tab::context &&
                      situation_.view == ui::View::instrument && situation_.has_sound && !load_into_;
    // F2 is TRACK FX (0060; issue #86), in both views.
    const bool fx = !options_.fullscreen && switcher_.shown() == ui::Tab::track_fx;
    // F4 is MASTER (0066; issue #87), in both views.
    const bool master = !options_.fullscreen && switcher_.shown() == ui::Tab::master;
    // F3 is MODULATORS (0064; issue #120), in both views.
    const bool mods = !options_.fullscreen && switcher_.shown() == ui::Tab::modulators;
    // In SCENES, CONTEXT is the SONG CHAIN (0074, 0170; issue #146).
    const bool chain = !options_.fullscreen && switcher_.shown() == ui::Tab::context &&
                       situation_.view == ui::View::scenes;
    if (recent != recent_shown_ || clip != clip_shown_ || fx != fx_shown_ || master != master_shown_ ||
        mods != mods_shown_ || chain != chain_shown_ || force_bottom_) {
        recent_shown_ = recent;
        clip_shown_ = clip;
        fx_shown_ = fx;
        master_shown_ = master;
        mods_shown_ = mods;
        chain_shown_ = chain;
        force_bottom_ = false;
        recent_.setVisible(recent && !layout_.bottom_content.empty());
        clip_bar_.setVisible(clip && !layout_.bottom_content.empty());
        track_fx_.setVisible(fx && !layout_.bottom_content.empty());
        master_tab_.setVisible(master && !layout_.bottom_content.empty());
        modulators_.setVisible(mods && !layout_.bottom_content.empty());
        chain_.setVisible(chain && !layout_.bottom_content.empty());
        export_panel_.setVisible(chain && export_open_ && !layout_.bottom_content.empty()); // issue #160
        bottom_content_.setVisible(!recent && !clip && !fx && !master && !mods && !chain && !options_.fullscreen &&
                                   !layout_.bottom_content.empty());
        if (!clip) {
            clip_bar_.open_recent(false);
        }
    }
    clip_bar_.recent().setVisible(clip && clip_bar_.recent_open() && !options_.fullscreen);

    if (dirty == 0) {
        return;
    }

    (void)s;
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
    repaint(); // the frame's ground changes with the visuals under it (issue #89)
}

void FrameComponent::open_gif_file()
{
    // LOAD GIF... (issue #89): asynchronous, the message thread never waits.
    // Issue #274: through file_picker (Android: a copy in the app's imports).
    file_picker::open_file(
        gif_chooser_, "Load a GIF for the visuals", juce::File::getSpecialLocation(juce::File::userPicturesDirectory),
        "*.gif", platform::app_folder(platform::AppFolder::imports),
        [safe = juce::Component::SafePointer<FrameComponent>(this)](const juce::File& file, const juce::String& error) {
            if (safe == nullptr) {
                return;
            }
            if (error.isNotEmpty()) {
                safe->post_message("CAN'T LOAD THE GIF: " + error, ui::MessageKind::failure);
            } else if (file != juce::File()) {
                safe->visuals_->load_file(file);
            }
            safe->grabKeyboardFocus();
        });
}

void FrameComponent::post_message(const juce::String& text, ui::MessageKind kind)
{
    top_bar_.post_message(text, kind);
}

void FrameComponent::attach_inputs(platform::InputManager& inputs, juce::File mapping_file)
{
    inputs_ = &inputs;
    // Debug (--demo-learn, --demo-mappings; issue #389): the user's mapping
    // file is let go, so nothing (a migration, a FORGET, a learn) is saved.
    mapping_file_ = options_.demo_mapping ? juce::File() : std::move(mapping_file);
    // Issue #98 (ADR 0121): a mapping learned before REC / KEEP had STOP and
    // the take length; their bindings move to the actions that do that now,
    // and the file is saved so.
    {
        engine::Mapping mapping = inputs.mapper().mapping();
        if (ui::migrate_take_actions(mapping) > 0) {
            inputs.set_mapping(std::move(mapping));
            if (mapping_file_ != juce::File()) {
                (void)platform::save_mapping_file(inputs.mapper().mapping(), mapping_file_);
            }
            post_message("MAPPING: STOP ACTIONS ARE NOW KEEP 4 / KEEP N BARS", ui::MessageKind::info);
        }
    }
    // Issue #290 (ADR 0332): MUTE MODE and SOLO MODE are gone; a binding to
    // either is dropped, with a note in the log, and the file saved so.
    {
        engine::Mapping mapping = inputs.mapper().mapping();
        if (const auto dropped = ui::drop_mode_actions(mapping); dropped > 0) {
            inputs.set_mapping(std::move(mapping));
            if (mapping_file_ != juce::File()) {
                (void)platform::save_mapping_file(inputs.mapper().mapping(), mapping_file_);
            }
            juce::Logger::writeToLog(juce::Time::getCurrentTime().toString(false, true, true, true) + "  input mapping: "
                                     + juce::String(static_cast<int>(dropped))
                                     + " binding(s) to MUTE MODE / SOLO MODE dropped (removed, ADR 0332)");
        }
    }
    // Issue #360 (ADR 0385): HUM's TO CLIP is gone from SHAPE; a binding to it
    // is dropped the same way (HUM is learned on the CLIP BAR: clip_hum).
    {
        engine::Mapping mapping = inputs.mapper().mapping();
        if (const auto dropped = ui::drop_hum_to_clip_actions(mapping); dropped > 0) {
            inputs.set_mapping(std::move(mapping));
            if (mapping_file_ != juce::File()) {
                (void)platform::save_mapping_file(inputs.mapper().mapping(), mapping_file_);
            }
            juce::Logger::writeToLog(juce::Time::getCurrentTime().toString(false, true, true, true) + "  input mapping: "
                                     + juce::String(static_cast<int>(dropped))
                                     + " binding(s) to SHAPE's HUM TO CLIP dropped (HUM is on the CLIP BAR, ADR 0385)");
        }
    }
    // Issue #128: a mapping saved before has no macro knobs; K1-K8 (CC 70-77)
    // are added, unless their CC patterns or actions are already bound.
    {
        engine::Mapping mapping = inputs.mapper().mapping();
        if (ui::add_macro_knobs(mapping) > 0) {
            inputs.set_mapping(std::move(mapping));
            if (mapping_file_ != juce::File()) {
                (void)platform::save_mapping_file(inputs.mapper().mapping(), mapping_file_);
            }
            post_message("MAPPING: MACROS ON K1-K8 (CC 70-77)", ui::MessageKind::info);
        }
    }
    // ADR 0188: a target row's depth learned before is its TO now.
    {
        engine::Mapping mapping = inputs.mapper().mapping();
        if (ui::migrate_mod_depth_actions(mapping) > 0) {
            inputs.set_mapping(std::move(mapping));
            if (mapping_file_ != juce::File()) {
                (void)platform::save_mapping_file(inputs.mapper().mapping(), mapping_file_);
            }
            post_message("MAPPING: TARGET DEPTHS ARE NOW TO", ui::MessageKind::info);
        }
    }
    knob_order_.load(inputs.mapper().mapping().knob_ccs); // issue #236: the knobs heard before
    top_bar_.set_mapping(&inputs.mapper().mapping());
    switcher_tiles_.set_mapping(&inputs.mapper().mapping());
    tracks_row_.set_mapping(&inputs.mapper().mapping());
    midi_fx_row_.set_mapping(&inputs.mapper().mapping());
    track_fx_.set_mapping(&inputs.mapper().mapping());
    master_tab_.set_mapping(&inputs.mapper().mapping());
    modulators_.set_mapping(&inputs.mapper().mapping());
    scenes_.set_mapping(&inputs.mapper().mapping());
    chain_.set_mapping(&inputs.mapper().mapping()); // issue #149
    export_panel_.set_mapping(&inputs.mapper().mapping()); // issue #160
    hum_panel_.set_mapping(&inputs.mapper().mapping());    // issue #356
    from_set_.set_mapping(&inputs.mapper().mapping());     // issue #450
    clip_bar_.set_mapping(&inputs.mapper().mapping());
    sound_in_.set_mapping(&inputs.mapper().mapping());
    sound_picker_.set_mapping(&inputs.mapper().mapping());
    keymap_editor_.set_mapping(&inputs.mapper().mapping());
    recent_.set_mapping(&inputs.mapper().mapping());
    visuals_->set_mapping(&inputs.mapper().mapping());
    // Learned MIDI controls drive the bar and the TRACKS row (0070, 0052:
    // everything is mappable).
    inputs.on_app_action = [this](const engine::AppAction& a) {
        if (a.name == engine::free_knob_action) {
            free_knob_->turn(a, now_ms()); // issue #131: an unlearned CC turns the control touched last
            return;
        }
        if (macro_knobs_->route(a, now_ms())) {
            return; // issue #128: K1-K8 turn the MACROs (or are free knobs)
        }
        if (a.continuous && assign_->learned_turn(a)) {
            return; // issue #127: the held ASN pad assigns the knob's control instead
        }
        perform_app_action(a);
    };
    // MIDI learn: with a part picked, the next MIDI control is bound to it.
    inputs.intercept = [this](const engine::ControlEvent& e) {
        // Issue #236 (ADR 0275): every CC an input sends counts in its knobs'
        // order (learned or not); the message's input and channel for the
        // knob number of the free knob message it may become.
        if (e.type == engine::ControlEventType::axis) {
            if (const auto cc = engine::midi_cc_of(e.control.view())) {
                knob_input_ = input_name(e);
                knob_channel_ = cc->channel;
                (void)knob_order_.hear(knob_input_, cc->cc);
            }
        }
        if (!suppress_control_.empty()) {
            if (now_ms() < suppress_until_ms_ && e.control.view() == suppress_control_) {
                return true; // the rest of the learned gesture (a CC sweep, the release)
            }
            suppress_control_.clear();
        }
        // ADR 0206: MAPPINGS... lights the moved control's row; in MIDI learn
        // with no part picked, WHAT'S MAPPED? (the event still plays).
        if (mappings_.is_open() && ui::learnable_control(e)) {
            mappings_.reveal(e.control.view());
        }
        if (top_bar_.learn().on() && top_bar_.learn().target().empty()) {
            what_is_mapped(e);
            return false;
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
    if (options_.demo_mapping) {
        // Debug (--demo-learn, --demo-mappings; issue #389): a made-up mapping
        // with learned bindings, this session only (no file, see above).
        use_mapping(ui::demo_learn::mapping());
    }
    if (!options_.demo_learn_target.empty()) {
        top_bar_.set_learn(true);
        top_bar_.learn().select(options_.demo_learn_target); // the part waits for a control
    }
    if (options_.mappings) {
        open_mappings(); // debug: --mappings (issue #181), --demo-mappings (issue #389)
    }
    if (options_.sounds || options_.sounds_mine || options_.sounds_instruments) {
        open_sounds(); // debug: --sounds (issue #182)
        if (options_.sounds_mine) {
            sound_picker_.show_mine(); // debug: --sounds-mine (issue #195)
        } else if (options_.sounds_instruments) {
            sound_picker_.show_instruments(); // debug: --sounds-instruments (issue #245)
            sound_picker_.finish_pack_listing(); // the first frame shows the packs
        }
    }
    if (options_.save_sound) {
        open_save_sound(); // debug: --save-sound (issue #194)
    }
    if (options_.get_voices) {
        open_get_voices(); // debug: --get-voices (issue #394)
        get_voices_.finish_listing(); // the first frame shows the list
    }
}

std::string FrameComponent::input_name(const engine::ControlEvent& e)
{
    // Issue #236: the MIDI input's name (the knobs' order is by input).
    const std::pair<std::uint32_t, std::uint32_t> key{e.source, e.device};
    for (const auto& [k, name] : input_names_) {
        if (k == key) {
            return name;
        }
    }
    std::string name;
    if (inputs_ != nullptr) {
        const auto source = inputs_->source_name(e.source);
        for (const auto& d : inputs_->devices()) {
            if (d.source == source && d.device == e.device) {
                name = d.name.toStdString();
                break;
            }
        }
        if (name.empty()) {
            name = source.isNotEmpty() ? source.toStdString() : std::string("MIDI");
        } else {
            input_names_.emplace_back(key, name); // a device known by name: kept
        }
    }
    return name;
}

bool FrameComponent::knob_learned(int channel, int cc) const
{
    return inputs_ != nullptr && ui::knob_learned(inputs_->mapper(), model_.modulators().settings, channel, cc);
}

std::optional<int> FrameComponent::knob_number(const engine::AppAction& knob) const
{
    // The message being handled came from knob_input_ (the intercept saw it first).
    return knob_order_.knob(knob_input_, knob.cc, [&](int cc) { return knob_learned(knob.channel, cc); });
}

int FrameComponent::knob_count() const
{
    // The input that sent the last CC; before any, the first one remembered.
    const std::string* input = &knob_input_;
    if (input->empty() && !knob_order_.inputs().empty()) {
        input = &knob_order_.inputs().front().input;
    }
    return knob_order_.count(*input, [&](int cc) { return knob_learned(knob_channel_, cc); });
}

void FrameComponent::save_knob_order()
{
    if (inputs_ == nullptr || inputs_->mapper().mapping().knob_ccs == knob_order_.inputs()) {
        return;
    }
    auto mapping = inputs_->mapper().mapping();
    mapping.knob_ccs = knob_order_.inputs();
    inputs_->set_mapping(std::move(mapping)); // the mapper ignores it; blocks keep their pointer
    if (mapping_file_ != juce::File()) {
        (void)platform::save_mapping_file(inputs_->mapper().mapping(), mapping_file_);
    }
}

std::optional<float> FrameComponent::knob_normal(const std::string& action)
{
    // Issue #131: only value actions are a free knob's targets.
    if (const auto tfx = ui::parse_track_fx_action(action)) {
        return ui::is_track_fx_value_action(action) ? track_fx_.knob_normal(*tfx) : std::nullopt;
    }
    if (const auto mt = ui::parse_master_action(action)) {
        return ui::is_master_value_action(action) ? master_tab_.knob_normal(*mt) : std::nullopt;
    }
    if (const auto fx = ui::parse_midi_fx_action(action)) {
        return ui::is_midi_fx_value_action(action) ? midi_fx_row_.knob_normal(*fx) : std::nullopt;
    }
    if (const auto mod = ui::parse_mod_action(action)) {
        return ui::is_mod_value_action(action) ? modulators_.knob_normal(*mod) : std::nullopt; // issue #121
    }
    if (ui::parse_shape_action(action)) {
        return sound_in_.shape().knob_normal(action);
    }
    if (ui::is_keymap_value_action(action)) {
        return keymap_editor_.knob_normal(action); // issue #201
    }
    return std::nullopt;
}

std::optional<int> FrameComponent::choice_index(const std::string& action)
{
    if (const auto tfx = ui::parse_track_fx_action(action)) {
        return track_fx_.choice_index(*tfx);
    }
    if (const auto fx = ui::parse_midi_fx_action(action)) {
        return midi_fx_row_.choice_index(*fx);
    }
    if (ui::parse_shape_action(action)) {
        return sound_in_.shape().choice_index(action); // issue #241: SHAPE's
    }
    if (const auto mt = ui::parse_master_action(action)) {
        return master_tab_.choice_index(*mt); // issue #242
    }
    if (const auto mod = ui::parse_mod_action(action)) {
        return modulators_.choice_index(*mod); // issue #242: the editor's
    }
    return std::nullopt;
}

void FrameComponent::set_choice(const std::string& action, int option)
{
    if (const auto tfx = ui::parse_track_fx_action(action)) {
        track_fx_.set_choice(*tfx, option);
    } else if (const auto fx = ui::parse_midi_fx_action(action)) {
        midi_fx_row_.set_choice(*fx, option);
    } else if (ui::parse_shape_action(action)) {
        sound_in_.shape().set_choice(action, option); // issue #241: SHAPE's
    } else if (const auto mt = ui::parse_master_action(action)) {
        master_tab_.set_choice(*mt, option); // issue #242
    } else if (const auto mod = ui::parse_mod_action(action)) {
        modulators_.set_choice(*mod, option); // issue #242
    }
}

void FrameComponent::perform_app_action(const engine::AppAction& a)
{
    {
        if (a.name == ui::bar_action::undo || a.name == ui::bar_action::redo) {
            // Issue #451: as Ctrl+Z / Ctrl+Y, old routes included (keyPressed).
            if (a.pressed && !a.continuous) {
                const int code = a.name == ui::bar_action::undo ? 'z' : 'y';
                (void)keyPressed(juce::KeyPress(code, juce::ModifierKeys::commandModifier, 0));
            }
        } else if (const auto row = ui::parse_row_action(a.name)) {
            tracks_row_.perform(*row, a.pressed);
        } else if (const auto tab = ui::parse_tab_action(a.name)) {
            tab_press(*tab, a.pressed, ui::Source::midi); // F1-F4 learned (#154)
        } else if (const auto sound = ui::parse_sound_action(a.name)) {
            sound_action(*sound, a.pressed); // SOUND IN and RECENT SOUNDS (issue #81)
        } else if (const auto clip = ui::parse_clip_bar_action(a.name)) {
            clip_bar_.perform(*clip, a.pressed); // the CLIP BAR, following the selected track (issue #85)
        } else if (const auto tfx = ui::parse_track_fx_action(a.name)) {
            track_fx_.perform(*tfx, a); // TRACK FX, following the selected track (issue #86)
        } else if (const auto mt = ui::parse_master_action(a.name)) {
            master_tab_.perform(*mt, a); // MASTER (issue #87)
        } else if (const auto mod = ui::parse_mod_action(a.name)) {
            modulators_.perform(*mod, a); // MODULATORS (issue #120)
        } else if (const auto cl = ui::parse_clip_list_action(a.name)) {
            scenes_.perform_list(*cl, a.pressed, a.value, a.continuous); // a cell's clip list (issue #328)
        } else if (const auto sc = ui::parse_scene_action(a.name)) {
            scenes_.perform(*sc, a.pressed); // SCENES and the mapping's scenes, in both views (issue #88)
        } else if (const auto ch = ui::parse_chain_action(a.name)) {
            chain_.perform(*ch, a.pressed); // the SONG CHAIN, shown or not (issue #149)
        } else if (const auto fx = ui::parse_midi_fx_action(a.name)) {
            midi_fx_row_.perform(*fx, a); // the MIDI FX row, following the selected track (issue #84)
        } else if (ui::parse_shape_action(a.name)) {
            sound_in_.shape().perform(a); // SHAPE's controls and handles (issue #83)
        } else if (const auto k = ui::parse_keymap_action(a.name)) {
            // The keymap editor (issue #201): EDIT KEYMAP opens it, the rest act in it.
            if (!k->ctl) {
                if (a.pressed) {
                    open_keymap_editor(engine::SoundSlot::a);
                }
            } else {
                keymap_editor_.perform(a);
            }
        } else if (const auto v = ui::visuals::parse_action(a.name)) {
            visuals_->perform(*v, a.pressed, a.value, now_ms()); // the VIS strip's parts (issue #89)
        } else if (const auto hum = ui::parse_hum_action(a.name)) {
            hum_panel_.perform(*hum, a); // the hum preview, while it is open (issue #356)
        } else if (const auto fs = ui::parse_from_set_action(a.name)) {
            // FROM SET (issue #450): fromset_open opens (and closes) it, the rest act in it.
            if (*fs == ui::FromSetCtl::open && a.pressed && !a.continuous && !from_set_.is_open()) {
                open_from_set();
            } else {
                from_set_.perform(*fs, a);
            }
        } else if (const auto item = ui::parse_feedback_action(a.name)) {
            if (a.pressed) {
                feedback(*item); // issue #382: MANUAL, ASK, IDEA, REPORT A BUG, OPEN LOG FOLDER
            }
        } else if (a.name == ui::licence_action || a.name == ui::about_action) {
            // ABOUT... (issue #401, ADR 0421): "about" on ABOUT, "licence" on
            // AGPLv3 (issue #210); the action opens and closes it.
            if (a.pressed && licence_.is_open()) {
                licence_.close();
            } else if (a.pressed) {
                open_about(a.name == ui::about_action ? ui::LicenceTab::about : ui::LicenceTab::agpl);
            }
        } else {
            top_bar_.perform(a.name, a.pressed, now_ms());
        }
    }
}

bool FrameComponent::set_undo(bool redo)
{
    auto& history = model_.history();
    clip_bar_.flush_text(); // what is typed in a clip's TEXT is the last step (issue #459)
    if (redo ? !history.owns_redo() : !history.owns_undo()) {
        return false; // an old route's (issue #451: the areas not moved yet)
    }
    const auto outcome = redo ? history.redo() : history.undo();
    if (outcome == ui::SetHistory::Outcome::done) {
        update_blocks(~0u, now_ms());
    }
    show_undo_landed();
    return true;
}

void FrameComponent::show_undo_landed()
{
    if (const auto landed = model_.history().take_landed()) {
        const std::string text = (landed->redo ? "REDO \xc2\xb7 " : "UNDO \xc2\xb7 ") + landed->label;
        post_message(juce::String::fromUTF8(text.c_str()), ui::MessageKind::info);
    }
}

void FrameComponent::detach_inputs()
{
    if (inputs_ != nullptr) {
        inputs_->on_app_action = nullptr;
        inputs_->intercept = nullptr;
    }
    inputs_ = nullptr;
    top_bar_.set_mapping(nullptr);
    switcher_tiles_.set_mapping(nullptr);
    tracks_row_.set_mapping(nullptr);
    midi_fx_row_.set_mapping(nullptr);
    track_fx_.set_mapping(nullptr);
    master_tab_.set_mapping(nullptr);
    modulators_.set_mapping(nullptr);
    scenes_.set_mapping(nullptr);
    chain_.set_mapping(nullptr);
    export_panel_.set_mapping(nullptr);
    hum_panel_.set_mapping(nullptr);
    from_set_.set_mapping(nullptr);
    clip_bar_.set_mapping(nullptr);
    sound_in_.set_mapping(nullptr);
    sound_picker_.set_mapping(nullptr);
    keymap_editor_.set_mapping(nullptr);
    recent_.set_mapping(nullptr);
    visuals_->set_mapping(nullptr);
    mappings_.set_mapping(nullptr);
    mappings_.close();
}

void FrameComponent::apply_learned(const std::string& control, const std::string& app)
{
    if (inputs_ == nullptr) {
        return;
    }
    // A knob or a handle of SHAPE, or a MIDI FX knob, is a value action: a CC
    // sets it (issues #83, #84).
    const bool value = ui::is_shape_value_action(app) || ui::is_midi_fx_value_action(app) ||
                       ui::is_track_fx_value_action(app) || // issue #86
                       ui::is_master_value_action(app) ||   // issue #87
                       ui::visuals::is_value_action(app) ||  // issue #89: intensity
                       ui::is_mod_value_action(app) ||       // issue #121: the modulator editor's knobs
                       ui::is_clip_list_value_action(app) ||  // issue #328: the clip list's encoder
                       ui::is_hum_value_action(app);          // issue #356: the hum preview's choices
    // ADR 0206: the line in words; a MIDI note that played notes says so,
    // with UNDO (the mapping as it was) for 5 s.
    const auto utf8 = [](const std::string& s) { return juce::String(juce::CharPointer_UTF8(s.c_str())); };
    const juce::String line = utf8(ui::control_words(control, true) + " " + std::string(ui::mapping_arrow) + " " +
                                   ui::app_action_words(app).text);
    auto before = inputs_->mapper().mapping();
    const auto warning = ui::notes_taken_warning(before, control);
    apply_mapping(ui::learn_binding(before, control, app, value), line);
    if (warning) {
        top_bar_.show_learn_note("LEARNED " + line, utf8(*warning), "UNDO",
                                 [this, before = std::move(before), line] { apply_mapping(before, "UNDID " + line); },
                                 5000.0);
    } else {
        top_bar_.show_learn_note({}, "LEARNED " + line, {}, nullptr, 3000.0);
    }
}

void FrameComponent::what_is_mapped(const engine::ControlEvent& e)
{
    // A MIDI press or a moved axis (as learn takes), or a computer key's press.
    const auto control = e.control.view();
    const bool key = control.starts_with("key:") && e.type == engine::ControlEventType::press;
    if (inputs_ == nullptr || (!key && !ui::learnable_control(e))) {
        return;
    }
    if (control == shown_control_ && top_bar_.learn_note_shown() && now_ms() < shown_until_ms_) {
        return; // a CC's sweep: the line is up already
    }
    const auto info = ui::find_control(inputs_->mapper().mapping(), control);
    const auto utf8 = [](const std::string& s) { return juce::String(juce::CharPointer_UTF8(s.c_str())); };
    std::function<void()> forget;
    if (info.kind == ui::ControlInfo::Kind::learned) {
        forget = [this, c = info.control, line = utf8(info.line)] {
            if (inputs_ != nullptr) {
                apply_mapping(ui::forget_control(inputs_->mapper().mapping(), c), "FORGOT " + line);
                top_bar_.show_learn_note({}, "FORGOT " + line, {}, nullptr, 3000.0);
            }
        };
    }
    top_bar_.show_learn_note("WHAT'S MAPPED?", utf8(info.line), forget ? "FORGET" : "", std::move(forget), 4000.0);
    shown_control_ = info.control;
    shown_until_ms_ = now_ms() + 250.0;
    if (!info.app.empty()) {
        top_bar_.learn().flash(info.app, now_ms()); // the bound part's frame, if it is on screen
    }
}

void FrameComponent::open_mappings()
{
    if (inputs_ == nullptr) {
        post_message("NO INPUT MAPPING", ui::MessageKind::failure);
        return;
    }
    mappings_.open(&inputs_->mapper().mapping());
}

void FrameComponent::show_set_name()
{
    if (!options_.demo_set_name.empty()) {
        // debug: --demo-set-name (issue #386): a named set with unsaved
        // changes, shown only; the session's own name and state are untouched.
        top_bar_.set_set_name(juce::String(options_.demo_set_name), true);
        return;
    }
    if (sets_ != nullptr) {
        top_bar_.set_set_name(juce::String(sets_->name()), sets_->dirty());
    }
}

void FrameComponent::open_about(ui::LicenceTab tab)
{
    // ABOUT... (issue #401; LICENCE..., issue #210): over everything under the
    // bar, MAPPINGS... too.
    mappings_.close();
    licence_.open(tab);
}

void FrameComponent::apply_mapping(engine::Mapping mapping, const juce::String& done)
{
    if (inputs_ == nullptr) {
        return;
    }
    use_mapping(std::move(mapping));
    if (mapping_file_ == juce::File() || platform::save_mapping_file(inputs_->mapper().mapping(), mapping_file_)) {
        post_message(done + ", SAVED", ui::MessageKind::info);
    } else {
        post_message(done + ", COULD NOT SAVE THE MAPPING", ui::MessageKind::failure);
    }
}

void FrameComponent::use_mapping(engine::Mapping mapping)
{
    if (inputs_ == nullptr) {
        return;
    }
    inputs_->set_mapping(std::move(mapping));
    top_bar_.set_mapping(&inputs_->mapper().mapping());
    tracks_row_.set_mapping(&inputs_->mapper().mapping());
    midi_fx_row_.set_mapping(&inputs_->mapper().mapping());
    track_fx_.set_mapping(&inputs_->mapper().mapping());
    master_tab_.set_mapping(&inputs_->mapper().mapping());
    modulators_.set_mapping(&inputs_->mapper().mapping());
    scenes_.set_mapping(&inputs_->mapper().mapping());
    chain_.set_mapping(&inputs_->mapper().mapping());
    export_panel_.set_mapping(&inputs_->mapper().mapping());
    hum_panel_.set_mapping(&inputs_->mapper().mapping());
    from_set_.set_mapping(&inputs_->mapper().mapping());
    clip_bar_.set_mapping(&inputs_->mapper().mapping());
    sound_in_.set_mapping(&inputs_->mapper().mapping());
    sound_picker_.set_mapping(&inputs_->mapper().mapping());
    keymap_editor_.set_mapping(&inputs_->mapper().mapping());
    recent_.set_mapping(&inputs_->mapper().mapping());
    visuals_->set_mapping(&inputs_->mapper().mapping());
    mappings_.set_mapping(&inputs_->mapper().mapping()); // issue #181
}

} // namespace pun::app

// ---------------------------------------------------------------------------
// SOUND IN and RECENT SOUNDS (issue #81)

namespace pun::app {

void FrameComponent::attach_sounds(engine::Engine& engine, platform::TakeLibrary* library,
                                   platform::RecentSounds* recent)
{
    loader_.attach(engine, library, recent);
    loader_.post_message = [this](const std::string& text, ui::MessageKind kind) { post_message(juce::String(text), kind); };
    recent_sounds_ = recent;
    recent_revision_ = ~0ull;
    poll_recent();
    // Issue #199: imports convert their samples to the engine's rate.
    sound_picker_.engine_rate = [&engine] { return engine.sample_rate(); };
    keymap_editor_.engine_rate = [&engine] { return engine.sample_rate(); };
    if (!options_.import_file.empty()) {
        open_sounds(); // debug: --import=<file>
        (void)sound_picker_.import_file(options_.import_file);
    }
}

void FrameComponent::attach_clips(platform::ClipLibrary* library)
{
    clip_bar_.set_library(library);
    midi_fx_row_.set_library(library); // issue #446: PRINT keeps the original
    scenes_.set_library(library); // the clip list's RECENT CLIPS (issue #328)
}

void FrameComponent::attach_sets(engine::Engine& engine, std::filesystem::path folder,
                                 std::filesystem::path recent_file, SetSession::Recovery recovery)
{
    SetSession::Hooks hooks;
    hooks.row = [this]() -> const ui::TrackList& { return tracks_row_.track_list(); };
    hooks.opened = [this](ui::TrackList row) { set_opened(std::move(row)); };
    hooks.spectrum_overlay = [this]() -> ui::SpectrumOverlay& { return master_tab_.overlay(); }; // issue #226
    hooks.post_message = [this](const juce::String& text, ui::MessageKind kind) { post_message(text, kind); };
    hooks.return_focus = [this] { grabKeyboardFocus(); };
    // Autosave and recovery (issue #142): the offer in the message slot.
    hooks.show_offer = [this](const juce::String& text, bool can_recover) { top_bar_.show_offer(text, can_recover); };
    hooks.hide_offer = [this] { top_bar_.hide_offer(); };
    top_bar_.on_recover = [this] {
        if (sets_ != nullptr) {
            sets_->recover();
        }
    };
    top_bar_.on_discard = [this] {
        if (sets_ != nullptr) {
            sets_->discard_recovery();
        }
    };
    sets_ = std::make_unique<SetSession>(engine, model_, *this, std::move(hooks), std::move(folder),
                                         std::move(recent_file), std::move(recovery));
    from_set_.attach_preview(engine); // issue #449: a tap in FROM SET hears it
    top_bar_.on_set_command = [this](ui::SetCommand c) {
        if (c == ui::SetCommand::from_set) {
            open_from_set(); // issue #450: the panel, the set stays
        } else if (sets_ != nullptr) {
            sets_->command(c);
        }
    };
    top_bar_.set_menu_state = [this] { return sets_ != nullptr ? sets_->menu_state() : ui::SetMenuState{}; };
    // OPEN RECENT (issue #141).
    top_bar_.recent_sets = [this] { return sets_ != nullptr ? sets_->recent_menu() : ui::RecentSetMenu{}; };
    top_bar_.on_open_recent = [this](const std::filesystem::path& p) {
        if (sets_ != nullptr) {
            sets_->open_recent(p);
        }
    };
    top_bar_.on_clear_recent = [this] {
        if (sets_ != nullptr) {
            sets_->clear_recent();
        }
    };
    show_set_name();
}

void FrameComponent::attach_export(std::filesystem::path settings_file)
{
    export_panel_.set_settings_file(std::move(settings_file));
}

// FROM SET (issue #450, ADR 0474)

void FrameComponent::open_from_set()
{
    if (options_.view != ui::View::instrument) {
        toggle_view(); // SHAPE's place is INSTRUMENT's
    }
    // What else opens over the SOUND block gives way (SOUNDS... stays under it).
    save_sound_.cancel();
    if (keymap_editor_.is_open()) {
        keymap_editor_.close();
    }
    from_set_.open();
    apply_layout();
}

void FrameComponent::show_from_set_demo()
{
    // A made-up set (ui::demo_from_set_state) written to a temp file and
    // opened as any other: pick (the recent sets), browse, hear (a clip
    // "playing": the preview stood in for), confirm (TRACK OVER asking),
    // copied (a clip copied into the selected track).
    const auto folder = std::filesystem::temp_directory_path() / "pun-demo-from-set";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const auto path = folder / "drums.punk3";
    if (!platform::SetFile::write(path, ui::demo_from_set_state())) {
        return;
    }
    const auto state = options_.demo_from_set;
    from_set_.recent_sets = [path, folder] {
        ui::RecentSetMenu m;
        m.items.push_back({path, "drums", false});
        m.items.push_back({folder / "jam-november.punk3", "jam-november", true});
        return m;
    };
    FromSetPanel::Preview p;
    p.sound = [this](const FromSetSource&, std::size_t track, engine::SoundSlot slot) {
        demo_from_set_playing_ = FromSetPlaying{track, false, slot, engine::no_clip, 0.0};
        return true;
    };
    p.clip = [this](const FromSetSource&, std::size_t track, engine::ClipId clip) {
        demo_from_set_playing_ = FromSetPlaying{track, true, engine::SoundSlot::a, clip, 0.0};
        return true;
    };
    p.stop = [this] { demo_from_set_playing_.reset(); };
    p.playing = [this] { return demo_from_set_playing_; };
    from_set_.set_preview(std::move(p));
    open_from_set();
    if (state == "pick") {
        return;
    }
    if (!from_set_.open_set(path)) {
        return;
    }
    if (state == "hear" || state == "copied") {
        from_set_.tap({ui::FromSetItem::clip, 3, 1}); // T04 BASS, CHORUS
        if (state == "copied") {
            from_set_.press(ui::FromSetKey::clip);
        }
    } else if (state == "confirm") {
        from_set_.tap({ui::FromSetItem::sound_a, 1, 0}); // something on the selected track first
        from_set_.press(ui::FromSetKey::sound);
        from_set_.tap({ui::FromSetItem::track, 0, 0});
        from_set_.press(ui::FromSetKey::track_over);
    }
}

// ---------------------------------------------------------------------------
// HUM TO CLIP (issue #356, ADR 0375)

void FrameComponent::open_hum(ui::HumSource source, std::function<void()> on_again)
{
    hum_panel_.open(std::move(source), std::move(on_again));
}

void FrameComponent::toggle_hum()
{
    if (hum_panel_.is_open()) {
        hum_panel_.close(); // as Esc: nothing is written
    } else {
        hum_panel_.open_last();
    }
}

ui::HumTrackSound FrameComponent::hum_track_sound()
{
    // The selected track's sound, A or B as SHAPE's controls are on.
    const auto& shape = model_.shape();
    const auto target = sound_in_.shape().controls().target();
    const auto slot = engine::has_sound(shape.zone, target) ? target : engine::SoundSlot::a;
    const auto& custom = tracks_row_.track_list().custom_name(shape.track);
    HumSoundKey key{shape.serial, shape.track, slot,
                    track_label(shape.track).toStdString() + (custom.empty() ? "" : " " + custom),
                    take_clip_name(shape.track)};
    if (hum_sound_key_ != key) {
        hum_sound_ = ui::hum_source_of(shape.has_zone ? shape.zone : engine::SamplerZone{}, slot, key.name);
        hum_sound_key_ = std::move(key);
    }
    return {hum_sound_key_->track, hum_sound_key_->label, hum_sound_};
}

std::string FrameComponent::take_clip_name(std::size_t engine_track) const
{
    // The name the track has from its sound or the player; a take on an
    // unnamed track is "T01 TAKE".
    const auto& custom = tracks_row_.track_list().custom_name(engine_track);
    return custom.empty() ? track_label(engine_track).toStdString() + " TAKE" : custom;
}

void FrameComponent::raise_hum()
{
    hum_panel_.setVisible(hum_panel_.is_open() && !options_.fullscreen);
    if (!hum_panel_.isVisible()) {
        return;
    }
    hum_panel_.toFront(false);
    // What opens over everything stays over it.
    for (auto* c : std::initializer_list<juce::Component*>{&visuals_->strip(), &visuals_->picker(), &mappings_, &licence_}) {
        if (c->isVisible()) {
            c->toFront(false);
        }
    }
}

void FrameComponent::set_export_open(bool open)
{
    if (open == export_open_) {
        return;
    }
    export_open_ = open;
    force_bottom_ = true; // update_blocks shows or hides it
    update_blocks(~0u, now_ms());
    if (open) {
        export_panel_.toFront(false);
        if (visuals_->strip_open()) {
            visuals_->strip().toFront(false);
        }
        if (visuals_->picker_open()) {
            visuals_->picker().toFront(false);
        }
    }
}

void FrameComponent::detach_sets(bool clean)
{
    top_bar_.on_set_command = {};
    top_bar_.set_menu_state = {};
    top_bar_.recent_sets = {};
    top_bar_.on_open_recent = {};
    top_bar_.on_clear_recent = {};
    top_bar_.on_recover = {};
    top_bar_.on_discard = {};
    top_bar_.hide_offer();
    if (sets_ != nullptr && clean) {
        sets_->end_cleanly(); // the recovery file goes (issue #142)
    }
    sets_.reset();
}

void FrameComponent::request_quit(std::function<void()> quit)
{
    if (sets_ == nullptr) {
        quit();
        return;
    }
    sets_->request_quit(std::move(quit));
}

void FrameComponent::set_opened(ui::TrackList row)
{
    // Another set replaced the old one: what pointed into it goes (issue #140).
    assign_->end();
    midi_fx_row_.close_detail();
    end_load_into();
    clip_bar_.set_opened();
    scenes_.set_opened();
    chain_.set_opened(); // issue #147: no selection
    export_panel_.set_opened(); // issue #160
    hum_panel_.close();         // issue #356: nothing is written into the new set
    from_set_.close();          // issue #450: its UNDO steps were the old set's
    sound_in_.shape().speech().set_opened(); // issue #353: nor are words typed into the old one
    speech_work_.forget();
    undo_focus_.reset();
    tracks_row_.set_row(std::move(row));
    update_blocks(~0u, now_ms());
    apply_layout();
}

juce::String FrameComponent::track_label(std::size_t engine_track) const
{
    // As the TRACKS row numbers it (its position), else the engine's.
    const auto& list = tracks_row_.track_list();
    const auto pos = list.position_of(engine_track);
    return "T" + juce::String(ui::track_number(pos ? *pos : engine_track));
}

void FrameComponent::detach_sounds()
{
    chooser_.reset();
    loader_.detach();
    recent_sounds_ = nullptr;
    sound_picker_.engine_rate = nullptr;
    keymap_editor_.engine_rate = nullptr;
}

void FrameComponent::poll_recent()
{
    if (options_.demo_sound_in) {
        if (recent_revision_ != 0) {
            recent_revision_ = 0;
            recent_entries_.clear();
            recent_.set_rows(ui::demo_recent_rows(juce::Time::currentTimeMillis()));
        }
        return;
    }
    if (recent_sounds_ == nullptr) {
        return;
    }
    // The index's revision is an atomic: the list is copied only on a change.
    const auto revision = recent_sounds_->revision();
    if (revision == recent_revision_) {
        return;
    }
    recent_revision_ = revision;
    recent_entries_ = recent_sounds_->entries();
    std::vector<ui::RecentRow> rows;
    rows.reserve(recent_entries_.size());
    for (const auto& e : recent_entries_) {
        ui::RecentRow r;
        r.name = e.name;
        r.bars = e.take.bars;
        r.root = e.take.root_state == "unknown" ? "?" : e.take.root_name;
        r.kept_at_unix_ms = e.take.kept_at_unix_ms;
        r.audio_missing = e.audio_missing;
        rows.push_back(std::move(r));
    }
    recent_.set_rows(std::move(rows));
}

void FrameComponent::latch_context()
{
    // LOAD (0021): RECENT SOUNDS shows in CONTEXT (F1).
    const double now = now_ms();
    switcher_.press(ui::Tab::context, now);
    switcher_.release(ui::Tab::context, now);
    update_blocks(~0u, now);
}

void FrameComponent::open_keymap_editor(engine::SoundSlot slot)
{
    if (options_.view != ui::View::instrument) {
        return;
    }
    if (!keymap_editor_.open(model_.state().selected, slot)) {
        post_message("NO KEYMAP ON THIS TRACK", ui::MessageKind::info);
    }
}

void FrameComponent::open_sounds()
{
    // Issue #182: on the selected track, over the SOUND block (INSTRUMENT).
    if (layout_.sound.empty() || options_.fullscreen) {
        return;
    }
    const auto sel = model_.state().selected;
    const auto& list = tracks_row_.track_list();
    const auto pos = list.position_of(sel);
    sound_picker_.open(sel, pos ? list.name(*pos) : std::string());
}

void FrameComponent::open_save_sound()
{
    // Issue #194: on the selected track, over the SOUND block (and the picker).
    // Pressed again while it is open (the learned control): SAVE.
    if (save_sound_.is_open()) {
        save_sound_.save();
        return;
    }
    if (layout_.sound.empty() || options_.fullscreen) {
        return;
    }
    const auto sel = model_.state().selected;
    const auto& list = tracks_row_.track_list();
    const auto pos = list.position_of(sel);
    save_sound_.open(sel, pos ? list.name(*pos) : std::string());
}

void FrameComponent::set_sounds_folder(std::filesystem::path folder)
{
    sound_picker_.set_folder(folder); // issue #195: MINE lists it
    save_sound_.set_folder(std::move(folder));
}

void FrameComponent::set_packs_folder(std::filesystem::path folder)
{
    sound_picker_.set_packs_folder(std::move(folder)); // issue #245
}

void FrameComponent::open_get_voices()
{
    // Issue #394: over the SOUND block (and the picker); the list is read again.
    if (layout_.sound.empty() || options_.fullscreen) {
        return;
    }
    get_voices_.open();
    get_voices_.toFront(false);
}

void FrameComponent::sound_action(const ui::SoundAction& action, bool pressed)
{
    using K = ui::SoundActionKind;
    switch (action.kind) {
    case K::recent_prev:
    case K::recent_next:
    case K::recent_load:
    case K::open_file: recent_.perform(action, pressed); break;
    case K::sounds: // issue #182: SOUNDS... and its â—€ â–¶ (closed: they open it)
    case K::sounds_prev:
    case K::sounds_next:
    case K::sounds_mine: // issue #195: the MINE tab
    case K::sounds_import: // issue #199: IMPORT...
    case K::sounds_instruments: // issue #245: the INSTRUMENTS tab
    case K::sounds_install_pack: // issue #245: INSTALL PACK...
    case K::sounds_get_voices: // issue #394: GET VOICES... (no picker needed)
        if (pressed) {
            open_get_voices();
        }
        break;
    case K::sounds_pack: // issue #253: a pack's own tab
        if (!pressed) {
            break;
        }
        if (!sound_picker_.is_open()) {
            open_sounds();
        }
        if (action.kind == K::sounds_pack) {
            if (sound_picker_.is_open()) {
                (void)sound_picker_.show_pack_key(action.pack); // not listed yet: shown when it is
            }
        } else if (action.kind == K::sounds_import) {
            sound_picker_.press_import();
        } else if (action.kind == K::sounds_mine) {
            if (sound_picker_.is_open()) {
                sound_picker_.show_mine();
            }
        } else if (action.kind == K::sounds_instruments || action.kind == K::sounds_install_pack) {
            if (sound_picker_.is_open()) {
                sound_picker_.show_instruments();
            }
            if (action.kind == K::sounds_install_pack) {
                sound_picker_.press_install(); // the install needs no open picker
            }
        } else if (action.kind != K::sounds) {
            sound_picker_.step(action.kind == K::sounds_next ? 1 : -1);
        }
        break;
    default: sound_in_.perform(action, pressed); break;
    }
}

void FrameComponent::load_recent(std::size_t row, std::size_t track, engine::SoundSlot into, bool keep_zone)
{
    if (row < recent_entries_.size()) {
        (void)loader_.load_recent(recent_entries_[row], track, now_ms(), into, keep_zone);
    }
}

void FrameComponent::load_file(const juce::File& file, std::size_t track, engine::SoundSlot into, bool keep_zone)
{
    (void)loader_.load_file(std::filesystem::path(file.getFullPathName().toWideCharPointer()), track, now_ms(), into,
                            keep_zone);
}

void FrameComponent::start_load_into(engine::SoundSlot into)
{
    // LOAD INTO A / B (0025, 0127): RECENT SOUNDS in CONTEXT, its next pick
    // into that sound.
    load_into_ = model_.state().selected;
    load_into_slot_ = into;
    recent_.set_note(into == engine::SoundSlot::b ? "LOAD INTO B: TAP A SOUND" : "LOAD INTO A: TAP A SOUND");
    latch_context();
}

void FrameComponent::end_load_into()
{
    if (load_into_) {
        load_into_.reset();
        recent_.set_note({});
    }
}

void FrameComponent::open_file(std::size_t track, engine::SoundSlot into, bool keep_zone)
{
    if (recent_sounds_ == nullptr) {
        return;
    }
    // Asynchronous: the message thread never waits on the dialog.
    // Issue #274: through file_picker (Android: a copy in the app's imports).
    file_picker::open_file(chooser_, "Open a sound file", juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                           "*.wav;*.wave;*.bwf;*.aif;*.aiff;*.aifc;*.flac",
                           platform::app_folder(platform::AppFolder::imports),
                           [safe = juce::Component::SafePointer<FrameComponent>(this), track, into,
                            keep_zone](const juce::File& file, const juce::String& error) {
                               if (safe == nullptr) {
                                   return;
                               }
                               if (error.isNotEmpty()) {
                                   safe->post_message("CAN'T OPEN: " + error, ui::MessageKind::failure);
                               } else if (file != juce::File()) {
                                   safe->load_file(file, track, into, keep_zone);
                               }
                               safe->grabKeyboardFocus(); // the instrument keys again
                           });
}

std::optional<std::size_t> FrameComponent::drop_target(int x, int y) const
{
    if (options_.fullscreen) {
        return std::nullopt;
    }
    if (tracks_row_.isVisible() && tracks_row_.getBounds().contains(x, y)) {
        if (const auto e = tracks_row_.engine_track_at(tracks_row_.getLocalPoint(this, juce::Point<int>(x, y)))) {
            return e;
        }
    }
    return model_.state().selected;
}

void FrameComponent::show_drop(std::optional<std::size_t> track)
{
    tracks_row_.set_drop_track(track);
    sound_in_.set_drop(track.has_value() && *track == model_.state().selected);
}

namespace {

std::vector<std::filesystem::path> drop_paths(const juce::StringArray& files)
{
    std::vector<std::filesystem::path> paths;
    paths.reserve(static_cast<std::size_t>(files.size()));
    for (const auto& f : files) {
        paths.emplace_back(juce::File{f}.getFullPathName().toWideCharPointer());
    }
    return paths;
}

} // namespace

bool FrameComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    // Any file: one we cannot read is refused with its reason, on the red line.
    // Issue #342: a set, whenever the sets are there.
    if (files.isEmpty()) {
        return false;
    }
    return recent_sounds_ != nullptr || (sets_ != nullptr && ui::route_drop(drop_paths(files)).opens_set());
}

void FrameComponent::show_drop_set(bool on)
{
    if (drop_set_ != on) {
        drop_set_ = on;
        repaint(drop_set_banner());
    }
}

juce::Rectangle<int> FrameComponent::drop_set_banner() const
{
    // Issue #342: across the middle of the frame, over the blocks.
    const int w = std::min(getWidth() - 32, 640);
    return getLocalBounds().withSizeKeepingCentre(std::max(w, 0), 72);
}

void FrameComponent::fileDragEnter(const juce::StringArray& files, int x, int y)
{
    // Issue #342 (ADR 0371): a set opens, whatever else is in the drop: no
    // track inverts, the banner says what happens.
    if (sets_ != nullptr && ui::route_drop(drop_paths(files)).opens_set()) {
        show_drop(std::nullopt);
        show_drop_set(true);
        return;
    }
    show_drop_set(false);
    // Issue #245: a pack goes to no track.
    const bool pack = !files.isEmpty() && ui::is_pack_file(std::filesystem::path(files[0].toWideCharPointer()));
    show_drop(pack ? std::nullopt : drop_target(x, y));
}

void FrameComponent::fileDragMove(const juce::StringArray& files, int x, int y)
{
    fileDragEnter(files, x, y);
}

void FrameComponent::fileDragExit(const juce::StringArray&)
{
    show_drop(std::nullopt);
    show_drop_set(false);
}

void FrameComponent::filesDropped(const juce::StringArray& files, int x, int y)
{
    show_drop_set(false);
    // Issue #342 (ADR 0371): a set opens as OPEN... does (the unsaved box
    // first), wherever it lands; the rest of the drop is ignored, and said.
    if (sets_ != nullptr) {
        if (const auto route = ui::route_drop(drop_paths(files)); route.opens_set()) {
            show_drop(std::nullopt);
            (void)sets_->open_from_outside(route.set, ui::drop_ignored_note(route.ignored));
            return;
        }
    }
    if (recent_sounds_ == nullptr) {
        return;
    }
    const auto target = drop_target(x, y);
    show_drop(std::nullopt);
    // A GIF is for the visuals (issue #89), wherever it lands.
    if (!files.isEmpty() && juce::File(files[0]).hasFileExtension("gif")) {
        visuals_->load_file(juce::File(files[0]));
        return;
    }
    // Issue #245 (ADR 0285): an instruments pack installs, wherever it lands
    // (off the message thread; the message slot says how it goes). SOUNDS...
    // open shows INSTRUMENTS.
    if (!files.isEmpty()) {
        const std::filesystem::path first(juce::File{files[0]}.getFullPathName().toWideCharPointer());
        if (ui::is_pack_file(first)) {
            (void)sound_picker_.install_pack(first);
            return;
        }
    }
    if (files.isEmpty() || !target) {
        return;
    }
    // Dropped on another track's cell: that track is selected, so its SOUND
    // IN shows the load. One track, one sound: the first file.
    if (*target != model_.state().selected) {
        (void)model_.select_track(*target);
    }
    // Issue #199 (ADR 0223): an SFZ or Decent Sampler instrument imports
    // onto the track as SOUNDS...' IMPORT... does (the picker opens on it, so
    // UNDO and DONE are there).
    const std::filesystem::path path(juce::File{files[0]}.getFullPathName().toWideCharPointer());
    if (ui::is_import_file(path)) {
        if (sound_picker_.is_open() && sound_picker_.picker().track() != *target) {
            sound_picker_.done();
        }
        if (!sound_picker_.is_open()) {
            open_sounds();
        }
        if (!sound_picker_.import_file(path) && !sound_picker_.is_open()) {
            post_message(juce::String(ui::cant_import_text("NO ROOM FOR SOUNDS... HERE")), ui::MessageKind::failure);
        }
        return;
    }
    load_file(juce::File(files[0]), *target);
}

} // namespace pun::app
