// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "ExportPanel.h"

#include "FilePicker.h"
#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/scenes_view.hpp>
#include <pun/ui/song_chain.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String utf8(const char* s)
{
    return juce::String::fromUTF8(s);
}

void draw_text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.7f, c);
}

juce::Rectangle<int> at(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

std::filesystem::path to_path(const juce::File& f)
{
    return std::filesystem::path(f.getFullPathName().toWideCharPointer());
}

juce::File to_file(const std::filesystem::path& p)
{
    return juce::File(juce::String(p.wstring().c_str()));
}

std::string path_utf8(const std::filesystem::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

platform::ExportFormat platform_format(const ui::ExportChoices& c)
{
    platform::ExportFormat f;
    f.type = ui::export_is_opus(c.format)   ? platform::ExportType::opus
             : ui::export_is_mp3(c.format)  ? platform::ExportType::mp3
             : ui::export_is_flac(c.format) ? platform::ExportType::flac
                                            : platform::ExportType::wav;
    f.kbps = ui::export_opus_kbps(c.format); // Opus only; 0 for the others
    switch (ui::export_format_bits(c.format)) {
    case 16: f.depth = platform::ExportDepth::int16; break;
    case 32: f.depth = platform::ExportDepth::float32; break;
    default: f.depth = platform::ExportDepth::int24; break;
    }
    f.rate = ui::export_rate_hz(ui::export_effective_rate(c.format, c.rate));
    return f;
}

} // namespace

// ---------------------------------------------------------------------------
// ExportRenderKey

ExportRenderKey::ExportRenderKey()
{
    setOpaque(true);
    set_colour(theme::green);
}

void ExportRenderKey::set_state(const juce::String& text, float fill, bool running)
{
    // The fill in whole pixels: a repaint only when it moves on screen.
    const auto px = [&](float f) { return static_cast<int>(std::floor(f * static_cast<float>(getWidth()))); };
    if (text == text_ && px(fill) == px(fill_) && running == running_) {
        fill_ = fill;
        return;
    }
    text_ = text;
    fill_ = fill;
    running_ = running;
    repaint();
}

void ExportRenderKey::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::tap && !running_ && on_tap) {
        on_tap();
    }
}

void ExportRenderKey::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    const auto green = theme::green;
    if (running_) {
        // Greyed while it runs (one export at a time); the progress fills it.
        const int w = static_cast<int>(std::floor(std::clamp(fill_, 0.0f, 1.0f) * static_cast<float>(r.getWidth())));
        g.setColour(theme::dim(green));
        g.fillRect(r.withWidth(w));
        g.setColour(green);
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
        draw_text(g, text_, r.reduced(10, 4), green, 22.0f, juce::Justification::centred);
        return;
    }
    if (unavailable()) {
        g.setColour(theme::dim(green));
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 2.0f, 3.0f);
        auto a = r.reduced(10, 8);
        draw_text(g, text_, a.removeFromTop(a.getHeight() * 3 / 5), theme::dim(green), 26.0f, juce::Justification::centred);
        draw_text(g, reason(), a, theme::dim(green), 13.0f, juce::Justification::centred);
        return;
    }
    g.setColour(green);
    g.drawRect(r, 3);
    draw_text(g, text_, r.reduced(10, 4), green, 28.0f, juce::Justification::centred);
}

// ---------------------------------------------------------------------------
// ExportPanel

ExportPanel::ExportPanel(ui::ViewModel& model) : model_(model), self_(std::make_shared<ExportPanel*>(this))
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    const auto add = [&](const std::string& name, const juce::String& word) {
        auto b = std::make_unique<TapButton>(word);
        b->set_colour(theme::green);
        b->on_tap = [this, name] { tapped(name); };
        addAndMakeVisible(*b);
        buttons_.emplace_back(name, std::move(b));
    };
    for (std::size_t i = 0; i < ui::export_range_count; ++i) {
        add("range" + std::to_string(i), str(ui::export_range_word(static_cast<ui::ExportRangeChoice>(i))));
    }
    for (std::size_t i = 0; i < ui::export_format_count; ++i) {
        add("format" + std::to_string(i), str(ui::export_format_word(static_cast<ui::ExportFormatChoice>(i))));
    }
    for (std::size_t i = 0; i < ui::export_rate_count; ++i) {
        add("rate" + std::to_string(i), str(ui::export_rate_word(static_cast<ui::ExportRateChoice>(i))));
    }
    for (std::size_t i = 0; i < ui::export_tail_count; ++i) {
        add("tail" + std::to_string(i), str(ui::export_tail_word(static_cast<ui::ExportTailChoice>(i))));
    }
    add("stems", "STEMS");
    add("normalize", "NORMALIZE");
    add("bars-", "-");
    add("bars+", "+");
    add("close", "CLOSE");
    add("change", "CHANGE");
    add("cancel", "CANCEL");
    render_key_.on_tap = [this] { (void)render(); };
    addAndMakeVisible(render_key_);
}

ExportPanel::~ExportPanel()
{
    *self_ = nullptr;
    chooser_.reset();
    job_.reset(); // a running export is cancelled and cleaned up
}

TapButton* ExportPanel::button(const std::string& name) noexcept
{
    for (auto& [n, b] : buttons_) {
        if (n == name) {
            return b.get();
        }
    }
    return nullptr;
}

void ExportPanel::set_settings_file(std::filesystem::path file)
{
    settings_file_ = std::move(file);
    if (!settings_file_.empty()) {
        const auto f = to_file(settings_file_);
        if (f.existsAsFile()) {
            choices_ = ui::parse_export_choices(f.loadFileAsString().toStdString());
        }
    }
    refresh(true);
}

void ExportPanel::choices_changed()
{
    if (!settings_file_.empty()) {
        const auto f = to_file(settings_file_);
        (void)f.getParentDirectory().createDirectory();
        (void)f.replaceWithText(str(ui::export_choices_text(choices_)));
    }
    refresh(true);
}

void ExportPanel::set_opened()
{
    folder_override_.clear();
    bars_override_ = 0;
    bars_scene_ = engine::no_scene;
    refresh(true);
}

void ExportPanel::resized()
{
    layout_ = ui::layout_export_panel(getWidth());
    const auto place = [&](const std::string& name, const ui::Rect& r) { button(name)->setBounds(at(r)); };
    for (std::size_t i = 0; i < ui::export_range_count; ++i) {
        place("range" + std::to_string(i), layout_.range[i]);
    }
    for (std::size_t i = 0; i < ui::export_format_count; ++i) {
        place("format" + std::to_string(i), layout_.format[i]);
    }
    for (std::size_t i = 0; i < ui::export_rate_count; ++i) {
        place("rate" + std::to_string(i), layout_.rate[i]);
    }
    for (std::size_t i = 0; i < ui::export_tail_count; ++i) {
        place("tail" + std::to_string(i), layout_.tail[i]);
    }
    place("stems", layout_.stems);
    place("normalize", layout_.normalize);
    place("bars-", layout_.bars_minus);
    place("bars+", layout_.bars_plus);
    place("close", layout_.close);
    place("change", layout_.change);
    place("cancel", layout_.cancel);
    render_key_.setBounds(at(layout_.render));
    refresh(true);
}

engine::SceneId ExportPanel::scene() const
{
    const auto s = hooks_.scene ? hooks_.scene() : engine::no_scene;
    return model_.scenes().find(s) != nullptr ? s : engine::no_scene;
}

std::optional<std::size_t> ExportPanel::selected() const
{
    auto s = hooks_.selected_step ? hooks_.selected_step() : std::nullopt;
    if (s && *s >= model_.chain().steps.size()) {
        s.reset();
    }
    return s;
}

std::uint32_t ExportPanel::scene_bars() const
{
    const auto s = scene();
    if (s != bars_scene_ || bars_override_ == 0) {
        const auto* row = model_.scenes().find(s);
        return row != nullptr ? std::max<std::uint32_t>(1, row->length_bars) : 1u;
    }
    return bars_override_;
}

std::filesystem::path ExportPanel::folder() const
{
    if (!folder_override_.empty()) {
        return folder_override_;
    }
    if (!base_folder_.empty()) {
        return base_folder_;
    }
    return platform::default_export_folder(hooks_.set_path ? hooks_.set_path() : std::filesystem::path{});
}

ui::ExportRunProgress ExportPanel::progress() const noexcept
{
    return job_ != nullptr ? job_->progress() : ui::ExportRunProgress{};
}

void ExportPanel::message(const juce::String& text, ui::MessageKind kind)
{
    if (hooks_.post_message) {
        hooks_.post_message(text, kind);
    }
}

void ExportPanel::tapped(const std::string& name)
{
    if (learning()) {
        return;
    }
    const auto index = [&](std::string_view prefix) {
        return static_cast<std::size_t>(std::stoi(name.substr(prefix.size())));
    };
    if (name.starts_with("range")) {
        choices_.range = static_cast<ui::ExportRangeChoice>(index("range"));
        choices_changed();
    } else if (name.starts_with("format")) {
        choices_.format = static_cast<ui::ExportFormatChoice>(index("format"));
        choices_changed();
    } else if (name.starts_with("rate")) {
        choices_.rate = static_cast<ui::ExportRateChoice>(index("rate"));
        choices_changed();
    } else if (name.starts_with("tail")) {
        choices_.tail = static_cast<ui::ExportTailChoice>(index("tail"));
        choices_changed();
    } else if (name == "stems") {
        choices_.stems = !choices_.stems;
        choices_changed();
    } else if (name == "normalize") {
        choices_.normalize = !choices_.normalize;
        choices_changed();
    } else if (name == "bars-" || name == "bars+") {
        const auto bars = ui::export_bars_after(scene_bars(), name == "bars-" ? -1 : 1);
        bars_scene_ = scene();
        bars_override_ = bars;
        refresh(true);
    } else if (name == "close") {
        if (hooks_.on_close) {
            hooks_.on_close();
        }
    } else if (name == "change") {
        choose_folder();
    } else if (name == "cancel") {
        cancel();
    }
}

void ExportPanel::choose_folder(bool then_render)
{
    if (file_picker::picks_documents() && !hooks_.choose_folder) {
        // Issue #274 (Android): a folder through the picker, which every
        // export of this run is copied out to.
        file_picker::choose_folder(chooser_, "Export to this folder", {},
                                   [weak = std::weak_ptr<ExportPanel*>(self_), then_render](
                                       const file_picker::FolderTarget& t) {
                                       const auto self = weak.lock();
                                       if (self == nullptr || *self == nullptr) {
                                           return;
                                       }
                                       ExportPanel& p = **self;
                                       if (t.document != nullptr) {
                                           p.out_folder_ = t.document;
                                           p.out_name_ = t.name;
                                       }
                                       p.refresh(true);
                                       if (then_render && p.out_folder_ != nullptr) {
                                           (void)p.render();
                                       }
                                   });
        return;
    }
    const auto done = [weak = std::weak_ptr<ExportPanel*>(self_)](const std::filesystem::path& p) {
        const auto self = weak.lock();
        if (self == nullptr || *self == nullptr) {
            return;
        }
        if (!p.empty()) {
            (*self)->folder_override_ = p; // this export only
        }
        (*self)->refresh(true);
    };
    if (hooks_.choose_folder) {
        hooks_.choose_folder(folder(), done);
        return;
    }
    auto initial = to_file(folder());
    while (!initial.exists() && initial.getParentDirectory() != initial) {
        initial = initial.getParentDirectory();
    }
    chooser_ = std::make_unique<juce::FileChooser>("Export to this folder", initial);
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                          [done](const juce::FileChooser& c) {
                              const auto r = c.getResult();
                              done(r == juce::File() ? std::filesystem::path{} : to_path(r));
                          });
}

bool ExportPanel::render()
{
    if (running()) {
        message("AN EXPORT IS RUNNING", ui::MessageKind::failure);
        return false;
    }
    refresh(true);
    if (!options_.can_render) {
        message(ui::export_failed_text(options_.render_reason).c_str(), ui::MessageKind::failure);
        return false;
    }
    if (file_picker::picks_documents() && out_folder_ == nullptr && !hooks_.choose_folder) {
        choose_folder(true); // issue #274: where the export goes, first
        return false;
    }
    // The set as a save captures it, now: later edits aren't in it.
    ExportJobSpec spec;
    spec.set = hooks_.capture ? hooks_.capture() : engine::SetState{};
    const double set_rate = model_.master_tab().sample_rate;
    spec.render = ui::export_render_settings(choices_, options_.effective, selected(), scene(), scene_bars(), set_rate);
    spec.write.folder = folder();
    spec.write.set_name = hooks_.set_name ? hooks_.set_name() : std::string();
    spec.write.stamp = platform::ExportStamp::now();
    spec.write.source_rate = spec.render.sample_rate;
    spec.write.format = platform_format(choices_);
    spec.write.normalize = choices_.normalize;
    spec.track_names =
        ui::export_track_names(spec.set.row, std::max<std::size_t>(ui::max_tracks, spec.set.tracks.size()));
    job_ = std::make_unique<ExportJob>(std::move(spec));
    job_->start();
    refresh(true);
    return true;
}

void ExportPanel::cancel()
{
    if (running()) {
        job_->cancel();
    }
}

void ExportPanel::finish_job()
{
    last_ = std::make_unique<ExportOutcome>(job_->outcome());
    job_.reset();
    const auto& o = *last_;
    switch (o.status) {
    case ExportOutcome::Status::done: {
        folder_override_.clear(); // CHANGE was for this export
        const auto name = path_utf8(o.mix.stem());
        auto t = str(ui::export_done_text(name, o.seconds));
        if (out_folder_ != nullptr) {
            // Issue #274 (Android): out to the picked folder.
            const auto copied = platform::copy_files_out(o.files, o.mix.parent_path(), *out_folder_);
            if (!copied) {
                message(t + ", NOT COPIED OUT: " + str(copied.reason), ui::MessageKind::failure);
                break;
            }
            t << " TO " << out_name_.toUpperCase();
        }
        if (hooks_.post_done) {
            hooks_.post_done(t, o.mix);
        } else {
            message(t, ui::MessageKind::info);
        }
        break;
    }
    case ExportOutcome::Status::cancelled: message(ui::export_cancelled_text, ui::MessageKind::info); break;
    case ExportOutcome::Status::failed: message(str(ui::export_failed_text(o.reason)), ui::MessageKind::failure); break;
    }
}

void ExportPanel::tick(double)
{
    if (job_ != nullptr && job_->finished()) {
        finish_job();
        refresh(true);
        return;
    }
    refresh(false);
}

void ExportPanel::refresh(bool force)
{
    const auto& chain = model_.chain();
    const auto sel = selected();
    const auto sc = scene();
    const bool run = running();
    const auto& tr = model_.state().transport;
    const auto& master = model_.master_tab();
    const auto bars = scene_bars();
    const bool learn = learning();
    const bool any_solo = model_.state().any_solo(); // issue #177: SOLO ON
    // What the panel is made from; nothing else moves it (cheap to compare).
    juce::String k;
    k << (any_solo ? 1 : 0) << "|" << static_cast<int>(chain.version) << "|" << static_cast<int>(chain.steps.size()) << "|"
      << (sel ? static_cast<int>(*sel) : -1) << "|" << static_cast<int>(sc) << "|" << static_cast<int>(bars) << "|"
      << model_.set_tempo_bpm() << "|" << static_cast<int>(tr.beats_per_bar) << "|" << (run ? 1 : 0) << "|"
      << (master.comp.on ? 1 : 0) << (master.limit.on ? 1 : 0) << "|" << master.sample_rate << "|" << str(ui::export_choices_text(choices_)) << "|"
      << static_cast<int>(model_.scenes().generation) << "|" << (learn ? 1 : 0) << "|"
      << (hooks_.track_count ? static_cast<int>(hooks_.track_count()) : 0) << "|" << getWidth();
    // The folder follows the set's file, CHANGE and --export-folder.
    k << "|" << str(path_utf8(hooks_.set_path ? hooks_.set_path() : std::filesystem::path{})) << "|"
      << str(path_utf8(folder_override_)) << "|" << str(path_utf8(base_folder_));
    if (learn) {
        k << "|" << str(learn_->marked()) << "|" << (mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : -1);
    }
    if (run) {
        const auto p = job_->progress();
        render_key_.set_state(str(ui::export_render_text(p)), ui::export_fill(p), true);
    }
    if (!force && k == key_) {
        return;
    }
    key_ = k;
    options_ = ui::export_range_options(choices_.range, chain.empty(), sel.has_value(), sc != engine::no_scene, run);

    // The buttons.
    for (std::size_t i = 0; i < ui::export_range_count; ++i) {
        auto* b = button("range" + std::to_string(i));
        b->set_unavailable(str(options_.reasons[i]));
        b->set_selected(static_cast<std::size_t>(options_.effective) == i);
    }
    for (std::size_t i = 0; i < ui::export_format_count; ++i) {
        button("format" + std::to_string(i))->set_selected(static_cast<std::size_t>(choices_.format) == i);
    }
    for (std::size_t i = 0; i < ui::export_rate_count; ++i) {
        const auto rate = ui::export_effective_rate(choices_.format, choices_.rate);
        auto* b = button("rate" + std::to_string(i));
        b->set_unavailable(str(ui::export_rate_reason(choices_.format, static_cast<ui::ExportRateChoice>(i))));
        b->set_selected(static_cast<std::size_t>(rate) == i);
    }
    for (std::size_t i = 0; i < ui::export_tail_count; ++i) {
        button("tail" + std::to_string(i))->set_selected(static_cast<std::size_t>(choices_.tail) == i);
    }
    button("stems")->set_selected(choices_.stems);
    button("normalize")->set_selected(choices_.normalize);
    const bool scene_range = options_.effective == ui::ExportRangeChoice::scene;
    button("bars-")->setVisible(scene_range);
    button("bars+")->setVisible(scene_range);
    button("bars-")->set_unavailable(bars <= 1 ? "MIN" : "");
    button("bars+")->set_unavailable(bars >= ui::export_max_bars ? "MAX" : "");
    button("cancel")->setVisible(run);
    button("change")->set_unavailable(run ? "EXPORTING" : "");

    // The length, the size and the note.
    const double music = ui::export_range_seconds(options_.effective, model_, sel, sc, bars);
    const int stems = choices_.stems ? static_cast<int>(hooks_.track_count ? hooks_.track_count() : 0) + 1 : 0; // and MASTER
    const auto bytes = platform::estimate_export_bytes(ui::export_estimate_seconds(music, choices_.tail), 2,
                                                       platform_format(choices_), master.sample_rate, stems);
    const bool approx = ui::export_is_flac(choices_.format) || ui::export_is_opus(choices_.format) ||
                        choices_.tail == ui::ExportTailChoice::until_silence;
    info_ = "LENGTH " + str(ui::export_length_text(music, choices_.tail)) + utf8(" \xc2\xb7 ") +
            str(ui::export_size_text(bytes, approx));
    if (choices_.stems) {
        info_ << utf8(" \xc2\xb7 STEMS");
    }
    if (const auto solo = ui::export_solo_note(any_solo); !solo.empty()) {
        info_ << utf8(" \xc2\xb7 ") << str(solo); // the render is the set as captured, solo included (0203)
    }
    note_ = str(ui::export_stems_note(choices_.stems, master.comp.on, master.limit.on,
                                      ui::export_is_lossy(choices_.format)));
    if (note_.isEmpty()) {
        note_ = str(ui::export_rate_note(choices_, master.sample_rate,
                                         platform::export_rate(platform_format(choices_), master.sample_rate)));
    }
    if (note_.isEmpty() && scene_range && sc != engine::no_scene) {
        const auto i = model_.scenes().index_of(sc);
        const auto* row = model_.scenes().find(sc);
        note_ = "SCENE " + str(ui::scene_number(i)) +
                (row != nullptr && !row->contents.name.empty() ? " " + str(row->contents.name) : juce::String());
    }
    bars_text_ = str(ui::export_bars_text(bars));
    if (!run) {
        // ~ 9 px a character at 16 px.
        folder_text_ = str(ui::shorten_folder(path_utf8(folder()), static_cast<std::size_t>(
                                                                       std::max(8, (layout_.folder.w - 12) / 9))));
        if (file_picker::picks_documents() && !hooks_.choose_folder) {
            // Issue #274 (Android): the picked folder, or asked at RENDER.
            folder_text_ = out_name_.isNotEmpty() ? out_name_.toUpperCase() : juce::String("PICKED AT RENDER");
        }
    }

    // RENDER.
    render_key_.set_unavailable(options_.can_render || run ? juce::String() : str(options_.render_reason));
    if (!run) {
        render_key_.set_state("RENDER", 0.0f, false);
    }

    // MIDI learn: the children stop acting; the panel picks RENDER.
    if (learn != laid_learn_) {
        laid_learn_ = learn;
        for (auto* c : getChildren()) {
            c->setInterceptsMouseClicks(!learn, !learn);
        }
    }
    repaint();
}

void ExportPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto green = theme::green;
    // The panel opens upward from the chain: a frame, open at the bottom.
    g.setColour(green);
    g.fillRect(0, 0, getWidth(), 2);
    g.fillRect(0, 0, 2, getHeight());
    g.fillRect(getWidth() - 2, 0, 2, getHeight());
    const auto label = [&](const ui::Rect& r, const char* s) { draw_text(g, s, at(r), theme::dim(green).brighter(0.6f), 14.0f); };
    label(layout_.range_label, "RANGE");
    label(layout_.format_label, "FORMAT");
    label(layout_.rate_label, "RATE");
    label(layout_.tail_label, "TAIL");
    label(layout_.folder_label, "FOLDER");
    if (options_.effective == ui::ExportRangeChoice::scene) {
        const auto r = at(layout_.bars);
        theme::draw_frame(g, r, green);
        draw_text(g, bars_text_, r.reduced(6, 2), green, 16.0f, juce::Justification::centred);
    }
    {
        auto r = at(layout_.info).reduced(6, 2);
        if (note_.isNotEmpty()) {
            draw_text(g, info_, r.removeFromTop(r.getHeight() / 2 + 2), green, 16.0f);
            draw_text(g, note_, r, theme::lavender, 12.0f);
        } else {
            draw_text(g, info_, r, green, 16.0f);
        }
    }
    draw_text(g, folder_text_, at(layout_.folder).reduced(6, 2), green, 16.0f);
}

void ExportPanel::paintOverChildren(juce::Graphics& g)
{
    if (!laid_learn_ || learn_ == nullptr) {
        return;
    }
    // RENDER, the panel's learn target: framed when picked, with its tag.
    const auto r = render_key_.getBounds();
    const auto name = ui::chain_action_name(ui::ChainAction::render);
    if (learn_->marked() == name) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    juce::String tag;
    if (mapping_ != nullptr) {
        if (const auto t = ui::learned_tag(*mapping_, name)) {
            tag = str(*t);
        }
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    if (tag.isEmpty()) {
        theme::unlearned_tag(g, box, label);
        return;
    }
    g.setFont(theme::font(10.0f));
    g.setColour(theme::lavender);
    g.fillRect(box);
    text_cache::draw(g, label, box, juce::Justification::centred, false, theme::background);
}

void ExportPanel::mouseDown(const juce::MouseEvent& e)
{
    if (!learning() || e.mods.isPopupMenu()) {
        return;
    }
    if (render_key_.getBounds().contains(e.getPosition())) {
        learn_->select(ui::chain_action_name(ui::ChainAction::render));
        repaint();
    }
}

} // namespace pun::app
