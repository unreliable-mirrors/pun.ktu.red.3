// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/speech_panel.hpp>

#include <algorithm>
#include <exception>

namespace pun::ui {

namespace {

std::size_t slot_index(engine::SoundSlot slot) noexcept
{
    return slot == engine::SoundSlot::b ? 1 : 0;
}

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// The panel's layout

SpeechPanelLayout layout_speech_panel(const Rect& area, bool undo)
{
    using namespace speech_panel;
    SpeechPanelLayout l;
    if (area.empty()) {
        return l;
    }
    int right = area.right();
    const auto key = [&](int w) {
        const Rect r{right - w, area.y, w, key_h};
        right = r.x - gap;
        return r;
    };
    if (undo) {
        l.undo = key(undo_w);
    }
    l.language = key(language_w);
    l.voice = key(voice_w);
    l.text = {area.x, area.y, std::max(0, right - area.x), key_h};
    l.line = {area.x, area.bottom() - line_h, area.w, line_h};
    const int y = area.y + key_h + gap;
    l.syllables = {area.x, y, area.w, std::max(0, l.line.y - 2 - y)};
    return l;
}

// ---------------------------------------------------------------------------
// The syllables

SyllableRow layout_syllables(const Rect& area, std::span<const int> widths, std::span<const std::uint32_t> words,
                             std::size_t show)
{
    using namespace speech_panel;
    SyllableRow out;
    const std::size_t n = std::min(widths.size(), words.size());
    if (area.empty() || n == 0) {
        return out;
    }
    const int rows = std::max(1, (area.h + gap) / (syllable_h + gap));
    const int h = std::min(area.h, syllable_h);
    show = std::min(show, n - 1);
    std::vector<Rect> all(n);
    std::vector<int> page_of(n);
    int page = 0;
    int row = 0;
    int x = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const int w = std::clamp(widths[i], syllable_min_w, std::max(syllable_min_w, area.w));
        x += x > 0 && words[i] != words[i - 1] ? word_gap : 0;
        if (x > 0 && x + w > area.w) {
            x = 0;
            if (++row == rows) {
                row = 0;
                ++page;
            }
        }
        all[i] = {area.x + x, area.y + row * (h + gap), w, h};
        page_of[i] = page;
        x += w;
    }
    out.pages = page + 1;
    out.page = page_of[show];
    for (std::size_t i = 0; i < n; ++i) {
        if (page_of[i] == out.page) {
            if (out.boxes.empty()) {
                out.first = i;
            }
            out.boxes.push_back(all[i]);
        }
    }
    return out;
}

std::string syllable_text(const engine::SpeechSyllable& syllable)
{
    return syllable.text.empty() ? "-" : syllable.text;
}

std::optional<std::size_t> syllable_at(std::span<const engine::SpeechSyllable> syllables, double position) noexcept
{
    if (syllables.empty()) {
        return std::nullopt;
    }
    const auto next = std::upper_bound(
        syllables.begin(), syllables.end(), position,
        [](double p, const engine::SpeechSyllable& s) { return p < static_cast<double>(s.start); });
    return next == syllables.begin() ? 0 : static_cast<std::size_t>(next - syllables.begin()) - 1;
}

std::vector<std::size_t> sounding_syllables(std::span<const engine::SpeechSyllable> syllables,
                                            const std::vector<Playhead>& heads)
{
    std::vector<std::size_t> out;
    for (const auto& h : heads) {
        if (const auto i = syllable_at(syllables, h.position)) {
            out.push_back(*i);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// The line

bool needs_kana(std::string_view language, std::string_view text) noexcept
{
    if (language != "ja" && !language.starts_with("ja-")) {
        return false;
    }
    const auto byte = [&](std::size_t i) { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned c = byte(i);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
            return true;
        }
        if (c == 0xf0 && byte(i + 1) >= 0xa0) { // U+20000 on: rare kanji (emoji are U+1Fxxx)
            return true;
        }
        if (c >= 0xe3 && c <= 0xe9 && byte(i + 1) >= 0x80 && byte(i + 2) >= 0x80) {
            const unsigned code = (c & 0x0fu) << 12 | (byte(i + 1) & 0x3fu) << 6 | (byte(i + 2) & 0x3fu);
            if ((code >= 0x3400 && code <= 0x4dbf) || (code >= 0x4e00 && code <= 0x9fff)) {
                return true;
            }
        }
    }
    return false;
}

std::string speech_error_text(std::string_view error)
{
    if (error.starts_with("no voice")) {
        return "THIS VOICE ISN'T ON THIS MACHINE: CHOOSE ANOTHER";
    }
    if (error.starts_with("no language")) {
        return "THIS LANGUAGE ISN'T ON THIS MACHINE: CHOOSE ANOTHER";
    }
    if (error.starts_with("the text is longer")) {
        return "THE TEXT IS TOO LONG: MAKE IT SHORTER";
    }
    if (error.find("UTF-8") != std::string_view::npos) {
        return "THE TEXT HAS LETTERS THAT CAN'T BE READ: TYPE IT AGAIN";
    }
    if (error == "out of memory") {
        return "NOT ENOUGH MEMORY TO MAKE THESE WORDS";
    }
    return "THESE WORDS COULDN'T BE MADE: TRY OTHERS";
}

SpeechLine speech_line(const SpeechLineInput& in)
{
    using Kind = SpeechLine::Kind;
    if (in.settings == nullptr) {
        return {};
    }
    if (needs_kana(in.settings->language, in.text)) {
        return {std::string(kana_hint), Kind::hint};
    }
    if (engine::speech_text_id(in.text) == 0) {
        return {"TYPE THE WORDS TO SING", Kind::info};
    }
    switch (in.wait) {
    case SpeechWait::failed: return {speech_error_text(in.error), Kind::error};
    case SpeechWait::cannot: return {"NEW WORDS CAN'T BE MADE ON THIS DEVICE", Kind::error};
    case SpeechWait::waiting:
    case SpeechWait::making:
        return {in.behind > 1 ? "MAKING THE WORDS: " + std::to_string(in.behind) + " TEXTS TO GO" : "MAKING THE WORDS",
                Kind::busy};
    case SpeechWait::none: break;
    }
    if (in.clip_text) {
        return {"THE CLIP PLAYING SINGS ITS OWN TEXT", Kind::info};
    }
    if (in.syllables == 0) {
        return {"NOTHING HERE CAN BE SAID IN THIS LANGUAGE", Kind::hint};
    }
    const std::string n = std::to_string(in.syllables) + (in.syllables == 1 ? " SYLLABLE" : " SYLLABLES");
    return {n + (in.settings->words == engine::SpeechWords::phrase ? ": EACH NOTE SAYS THEM ALL" : ": ONE A NOTE"),
            Kind::info};
}

// ---------------------------------------------------------------------------
// The voices and the languages

PickListLayout layout_pick_list(const Rect& area)
{
    using namespace pick_list;
    PickListLayout l;
    if (area.empty()) {
        return l;
    }
    int right = area.right();
    const auto key = [&](int w) {
        const Rect r{right - w, area.y, w, key_h};
        right = r.x - gap;
        return r;
    };
    l.close = key(close_w);
    l.down = key(page_w);
    l.up = key(page_w);
    l.title = {area.x, area.y, title_w, key_h};
    l.search = {l.title.right() + gap, area.y, std::max(0, right - l.title.right() - gap), key_h};
    const int columns = std::max(1, (area.w + gap) / (cell_w + gap));
    const int rows = std::max(1, (area.h - key_h) / (key_h + gap));
    const int w = (area.w - (columns - 1) * gap) / columns;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < columns; ++c) {
            l.cells.push_back({area.x + c * (w + gap), area.y + (r + 1) * (key_h + gap), w, key_h});
        }
    }
    return l;
}

void PickList::open(std::vector<PickItem> items, std::string chosen)
{
    items_ = std::move(items);
    chosen_ = std::move(chosen);
    search("");
}

void PickList::set_cells(std::size_t cells)
{
    cells = std::max<std::size_t>(1, cells);
    if (cells != cells_) {
        cells_ = cells;
        show_chosen();
    }
}

void PickList::search(std::string_view query)
{
    const std::string q = lower(query);
    found_.clear();
    for (std::size_t i = 0; i < items_.size(); ++i) {
        if (lower(items_[i].name).find(q) != std::string::npos || lower(items_[i].id).find(q) != std::string::npos) {
            found_.push_back(i);
        }
    }
    show_chosen();
}

void PickList::show_chosen()
{
    page_ = 0;
    for (std::size_t i = 0; i < found_.size(); ++i) {
        if (items_[found_[i]].id == chosen_) {
            page_ = static_cast<int>(i / cells_);
        }
    }
}

void PickList::turn(int by)
{
    page_ = std::clamp(page_ + by, 0, pages() - 1);
}

int PickList::pages() const noexcept
{
    return std::max(1, static_cast<int>((found_.size() + cells_ - 1) / cells_));
}

const PickItem* PickList::at(std::size_t cell) const noexcept
{
    const std::size_t i = static_cast<std::size_t>(page_) * cells_ + cell;
    return cell < cells_ && i < found_.size() ? &items_[found_[i]] : nullptr;
}

const PickItem* next_item(const std::vector<PickItem>& items, std::string_view id) noexcept
{
    if (items.empty()) {
        return nullptr;
    }
    const auto it = std::find_if(items.begin(), items.end(), [&](const PickItem& i) { return i.id == id; });
    return it == items.end() || it + 1 == items.end() ? &items.front() : &*(it + 1);
}

std::string item_name(const std::vector<PickItem>& items, std::string_view id)
{
    const auto it = std::find_if(items.begin(), items.end(), [&](const PickItem& i) { return i.id == id; });
    return it == items.end() ? std::string(id) : it->name;
}

// ---------------------------------------------------------------------------
// The sound before SPEECH

void SoundsBefore::keep(std::size_t track, engine::SoundSlot slot, const engine::SamplerSound& s)
{
    if (track >= max_tracks) {
        return;
    }
    auto& kept = kept_[track][slot_index(slot)];
    kept.reset();
    if (s.osc.on() || s.speech != nullptr || s.keymap != nullptr || s.sample != nullptr || s.source != nullptr) {
        kept = s;
    }
}

void SoundsBefore::drop(std::size_t track, engine::SoundSlot slot) noexcept
{
    if (track < max_tracks) {
        kept_[track][slot_index(slot)].reset();
    }
}

void SoundsBefore::clear() noexcept
{
    for (auto& track : kept_) {
        for (auto& sound : track) {
            sound.reset();
        }
    }
}

bool SoundsBefore::has(std::size_t track, engine::SoundSlot slot) const noexcept
{
    return track < max_tracks && kept_[track][slot_index(slot)].has_value();
}

std::optional<engine::SamplerSound> SoundsBefore::take(std::size_t track, engine::SoundSlot slot)
{
    if (track >= max_tracks) {
        return std::nullopt;
    }
    return std::exchange(kept_[track][slot_index(slot)], std::nullopt);
}

// ---------------------------------------------------------------------------
// Rendering

SpeechWork::~SpeechWork()
{
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void SpeechWork::run()
{
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stop_ || todo_.has_value(); });
        if (stop_) {
            return;
        }
        const engine::SpeechRequest request = *todo_;
        todo_.reset();
        lock.unlock();
        Result result;
        try {
            result = render_(request);
        } catch (const std::exception&) {
            result = {nullptr, "out of memory"};
        }
        lock.lock();
        done_ = std::move(result);
    }
}

void SpeechWork::update(double now_ms, const Missing& missing, const Add& add)
{
    if (making_) {
        std::optional<Result> result;
        {
            const std::lock_guard lock(mutex_);
            result = std::exchange(done_, std::nullopt);
        }
        if (result) {
            if (result->speech != nullptr) {
                add(*making_, result->speech);
            } else {
                failed_.emplace_back(*making_, result->error);
            }
            making_.reset();
            polled_ms_ = -1.0e9; // the next at once
        }
    }
    if (now_ms - polled_ms_ < poll_ms) {
        return;
    }
    polled_ms_ = now_ms;
    auto wanted = missing();
    std::erase_if(wanted, [this](const engine::SpeechRequest& q) {
        return std::any_of(failed_.begin(), failed_.end(), [&](const auto& f) { return f.first == q; });
    });
    behind_ = wanted.size();
    if (wanted.empty() || making_ || render_ == nullptr) {
        return;
    }
    making_ = wanted.front();
    {
        const std::lock_guard lock(mutex_);
        todo_ = making_;
    }
    if (!thread_.joinable()) {
        thread_ = std::thread([this] { run(); });
    }
    wake_.notify_one();
}

void SpeechWork::forget()
{
    failed_.clear();
    polled_ms_ = -1.0e9;
}

SpeechWait SpeechWork::wait_of(const engine::SpeechRequest& request) const
{
    if (render_ == nullptr) {
        return SpeechWait::cannot;
    }
    if (making_ && *making_ == request) {
        return SpeechWait::making;
    }
    const bool failed = std::any_of(failed_.begin(), failed_.end(), [&](const auto& f) { return f.first == request; });
    return failed ? SpeechWait::failed : SpeechWait::waiting;
}

std::string SpeechWork::error_of(const engine::SpeechRequest& request) const
{
    for (const auto& [failed, error] : failed_) {
        if (failed == request) {
            return error;
        }
    }
    return {};
}

} // namespace pun::ui
