// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/hum_preview.hpp>

#include <pun/engine/clip_store.hpp>
#include <pun/engine/take.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numbers>
#include <utility>

namespace pun::ui {

using engine::HumScale;
using engine::SoundSlot;

// ---------------------------------------------------------------------------
// The choices

namespace {

constexpr std::array<std::string_view, engine::hum_scale_count> scale_keys{
    "off", "major", "minor", "penta_major", "penta_minor", "dorian", "mixolydian"};

constexpr std::array<const char*, 12> root_names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

std::optional<int> whole(std::string_view s) noexcept
{
    int v = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (s.empty() || error != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

// 0 = C .. 11 = B, below 0 too.
int pitch_class(int note) noexcept
{
    return ((note % 12) + 12) % 12;
}

} // namespace

HumChoices tidy_hum_choices(HumChoices c) noexcept
{
    if (static_cast<std::size_t>(c.scale) >= engine::hum_scale_count) {
        c.scale = HumScale::off;
    }
    c.root = std::min(c.root, 11u);
    c.octaves = std::clamp(c.octaves, -hum_oct_max, hum_oct_max);
    c.strength = std::isfinite(c.strength) ? std::clamp(c.strength, 0.0, 1.0) : 1.0;
    if (static_cast<std::size_t>(c.from) > static_cast<std::size_t>(HumFrom::track_sound)) {
        c.from = HumFrom::sing;
    }
    if (!engine::is_take_length(c.bars)) {
        c.bars = engine::default_take_bars;
    }
    return c;
}

std::string hum_choices_text(const HumChoices& choices)
{
    const auto c = tidy_hum_choices(choices);
    return "scale=" + std::string(scale_keys[static_cast<std::size_t>(c.scale)]) + "\nroot=" + std::to_string(c.root) +
           "\noct=" + std::to_string(c.octaves) + "\nstrength=" + std::to_string(std::lround(c.strength * 100.0)) +
           "\nfrom=" + (c.from == HumFrom::sing ? "sing" : "track_sound") + "\nbars=" + std::to_string(c.bars) + "\n";
}

HumChoices parse_hum_choices(std::string_view text)
{
    HumChoices c;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const auto key = line.substr(0, eq);
        const auto value = line.substr(eq + 1);
        if (key == "scale") {
            for (std::size_t i = 0; i < scale_keys.size(); ++i) {
                if (scale_keys[i] == value) {
                    c.scale = static_cast<HumScale>(i);
                }
            }
        } else if (key == "from") {
            c.from = value == "track_sound" ? HumFrom::track_sound : HumFrom::sing;
        } else if (const auto v = whole(value)) {
            if (key == "root" && *v >= 0 && *v < 12) {
                c.root = static_cast<std::uint32_t>(*v);
            } else if (key == "oct") {
                c.octaves = *v;
            } else if (key == "strength") {
                c.strength = *v / 100.0;
            } else if (key == "bars" && *v > 0) {
                c.bars = static_cast<std::uint32_t>(*v);
            }
        }
    }
    return tidy_hum_choices(c);
}

const char* hum_root_name(std::uint32_t root) noexcept
{
    return root_names[root % 12];
}

std::string hum_oct_text(int octaves)
{
    return (octaves > 0 ? "+" : "") + std::to_string(octaves);
}

ValueSpec hum_strength_spec()
{
    return ValueSpec{0.0f, 100.0f, 100.0f, 0, Curve::linear, "%", false};
}

// ---------------------------------------------------------------------------
// What is turned into notes

HumSourceOf hum_source_of(const engine::SamplerZone& zone, SoundSlot slot, std::string name)
{
    HumSourceOf out;
    if (engine::speech_of(zone, slot) != nullptr) { // issue #350: spoken from its text
        out.reason = "SPEECH IS MADE FROM ITS TEXT: IT HAS NO RECORDING TO FIND NOTES IN";
        return out;
    }
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present) {
        out.reason = "THERE IS NO SOUND HERE YET";
        return out;
    }
    if (s.is_osc()) {
        out.reason = "AN OSCILLATOR HAS NO RECORDING TO FIND NOTES IN";
        return out;
    }
    if (s.is_keymap()) {
        out.reason = "A KEYMAP IS MANY SAMPLES: LOAD ONE RECORDING";
        return out;
    }
    const std::int64_t start = s.loop_on ? s.loop_start : s.start;
    std::int64_t end = s.loop_on ? s.loop_end : s.end;
    if (!s.has_wave() || !(s.rate > 0.0) || end <= start) {
        out.reason = "THE SOUND IS EMPTY";
        return out;
    }
    HumSource h;
    h.sound = s.wave;
    h.start = start;
    h.name = std::move(name);
    double speed = 1.0;
    if (s.shapeable && s.readout.frames > 0 && !s.readout.as_is) {
        h.heard = s.readout;
        speed = s.readout.speed > 0.0 ? s.readout.speed : 1.0;
    }
    const auto heard_frame = [&](std::int64_t frame) {
        return h.heard ? engine::shaped_frame(*h.heard, static_cast<double>(frame)) : static_cast<double>(frame);
    };
    const double tempo = s.shape.tempo_bpm > 0.0 && std::isfinite(s.shape.tempo_bpm) ? s.shape.tempo_bpm : 120.0;
    const std::uint32_t per_bar = s.shape.beats_per_bar == 0 ? engine::clip_beats_per_bar : s.shape.beats_per_bar;
    if (s.shapeable && s.shape.mode == engine::TimeMode::bars) {
        h.tempo_bpm = tempo;
        h.beats = (heard_frame(end) - heard_frame(start)) / s.rate * tempo / 60.0;
    } else if (s.shapeable && s.shape.mode == engine::TimeMode::speed && std::abs(speed - 1.0) < 1e-6) {
        // A take of 1, 2, 4 or 8 bars starts on its bar line: S moved off it
        // (a breath trimmed away) doesn't move the bars.
        const double bar_frames = 60.0 / tempo * per_bar * s.rate;
        const double bars = static_cast<double>(s.frames) / bar_frames;
        const double n = std::round(bars);
        if ((n == 1.0 || n == 2.0 || n == 4.0 || n == 8.0) && std::abs(bars - n) < 0.002 * n) {
            const auto at = static_cast<double>(start);
            const double one = s.loop_on ? at : std::floor(at / bar_frames + 0.002) * bar_frames;
            h.tempo_bpm = tempo;
            h.bar_one_seconds = (one - at) / s.rate;
            h.beats = (static_cast<double>(end) - one) / bar_frames * per_bar;
        }
    }
    // No more than the longest clip holds (without a tempo of its own, at 20
    // BPM, the slowest set).
    const double beat_seconds = 60.0 / (h.tempo_bpm > 0.0 ? h.tempo_bpm : 20.0);
    const double most = engine::ClipContents::max_beats * beat_seconds * s.rate * std::max(speed, 1.0);
    h.end = std::min(end, start + static_cast<std::int64_t>(std::ceil(most)));
    out.source = std::move(h);
    return out;
}

engine::HumTake hum_take_heard(engine::HumTake take, const HumSource& source)
{
    if (!source.heard || source.sound == nullptr) {
        return take;
    }
    const auto& shape = *source.heard;
    const double rate = source.sound->sample_rate();
    const double zero = engine::shaped_frame(shape, static_cast<double>(source.start));
    const auto at = [&](double seconds) {
        return (engine::shaped_frame(shape, static_cast<double>(source.start) + seconds * rate) - zero) / rate;
    };
    for (auto& n : take.notes) {
        n.start = at(n.start);
        n.end = at(n.end);
        n.pitch += shape.semitones;
    }
    // How far off concert pitch it is now, (-50, 50].
    const double cents = take.tuning_cents + 100.0 * shape.semitones;
    take.tuning_cents = cents - 100.0 * std::ceil(cents / 100.0 - 0.5);
    return take;
}

std::string free_clip_name(const std::string& name, const std::vector<std::string>& taken)
{
    const auto used = [&](const std::string& n) { return std::find(taken.begin(), taken.end(), n) != taken.end(); };
    if (name.empty() || !used(name)) {
        return name;
    }
    const auto base = engine::copy_name_base(name);
    for (std::size_t n = 2;; ++n) {
        if (auto next = engine::copy_name(base, n); !used(next)) {
            return next;
        }
    }
}

// ---------------------------------------------------------------------------
// The analysis

HumFinder::~HumFinder()
{
    if (future_.valid()) {
        future_.wait();
    }
}

void HumFinder::run(HumSource source)
{
    stale_ = false;
    future_ = std::async(std::launch::async, [source = std::move(source)] {
        if (source.sound == nullptr) {
            return engine::HumTake{};
        }
        return hum_take_heard(engine::find_hum_notes(*source.sound, source.start, source.end), source);
    });
}

void HumFinder::start(HumSource source)
{
    wanted_ = true;
    if (future_.valid()) {
        stale_ = true;
        next_ = std::move(source);
        return;
    }
    run(std::move(source));
}

void HumFinder::cancel() noexcept
{
    wanted_ = false;
    next_.reset();
    stale_ = future_.valid();
}

std::optional<engine::HumTake> HumFinder::poll()
{
    if (!future_.valid() || future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return std::nullopt;
    }
    auto take = future_.get();
    if (!stale_) {
        wanted_ = false;
        return take;
    }
    stale_ = false;
    if (next_) {
        HumSource next = std::move(*next_);
        next_.reset();
        run(std::move(next));
    }
    return std::nullopt;
}

bool HumFinder::wait(std::chrono::milliseconds timeout) const
{
    return !future_.valid() || future_.wait_for(timeout) == std::future_status::ready;
}

// ---------------------------------------------------------------------------
// The preview

void HumPreview::open(HumSource source, double set_tempo_bpm, std::uint32_t beats_per_bar)
{
    source_ = std::move(source);
    reason_.clear();
    read_track_.reset();
    read_label_.clear();
    set_tempo_ = set_tempo_bpm;
    meter_ = beats_per_bar;
    take_ = {};
    clip_ = {};
    phase_ = HumPhase::finding;
    finder_.start(source_);
}

void HumPreview::open_track(HumTrackSound sound, double set_tempo_bpm, std::uint32_t beats_per_bar)
{
    if (sound.from.source) {
        open(std::move(*sound.from.source), set_tempo_bpm, beats_per_bar);
    } else {
        close();
        set_tempo_ = set_tempo_bpm;
        meter_ = beats_per_bar;
        reason_ = std::move(sound.from.reason);
        phase_ = HumPhase::nothing;
    }
    read_track_ = sound.track;
    read_label_ = std::move(sound.label);
}

void HumPreview::open_sing(double set_tempo_bpm, std::uint32_t beats_per_bar)
{
    close();
    set_tempo_ = set_tempo_bpm;
    meter_ = beats_per_bar;
    source_.from = HumFrom::sing;
    phase_ = HumPhase::sing;
}

bool HumPreview::follows(const HumTrackSound& selected) const
{
    if (phase_ == HumPhase::nothing) {
        return selected.from.source || read_track_ != selected.track || reason_ != selected.from.reason ||
               read_label_ != selected.label;
    }
    return phase_ == HumPhase::no_notes && read_track_ && *read_track_ != selected.track;
}

bool HumPreview::update(double set_tempo_bpm, std::uint32_t beats_per_bar)
{
    auto take = finder_.poll(); // closed: the cancelled one is let go here
    if (phase_ == HumPhase::closed) {
        return false;
    }
    const bool song = set_tempo_bpm != set_tempo_ || beats_per_bar != meter_;
    set_tempo_ = set_tempo_bpm;
    meter_ = beats_per_bar;
    if (take) {
        ++analyses_;
        take_ = std::move(*take);
        make_clip();
        return true;
    }
    if (song && (phase_ == HumPhase::notes || phase_ == HumPhase::no_notes)) {
        make_clip();
        return true;
    }
    return false;
}

void HumPreview::close() noexcept
{
    phase_ = HumPhase::closed;
    finder_.cancel();
    source_ = {};
    reason_.clear();
    read_track_.reset();
    read_label_.clear();
    take_ = {};
    clip_ = {};
}

bool HumPreview::set_choices(const HumChoices& choices)
{
    const auto c = tidy_hum_choices(choices);
    if (c == choices_) {
        return false;
    }
    choices_ = c;
    if (phase_ == HumPhase::notes || phase_ == HumPhase::no_notes) {
        make_clip();
    }
    return true;
}

void HumPreview::make_clip()
{
    const std::uint32_t per_bar = meter_ == 0 ? engine::clip_beats_per_bar : meter_;
    settings_ = {};
    settings_.tempo_bpm = source_.tempo_bpm > 0.0 ? source_.tempo_bpm : set_tempo_;
    settings_.beats_per_bar = per_bar;
    settings_.bar_one_seconds = source_.bar_one_seconds;
    // A hair over a bar (a rounded frame) isn't another one.
    settings_.bars = source_.beats > 0.0
                         ? static_cast<std::uint32_t>(std::max(1.0, std::ceil(source_.beats / per_bar - 0.01)))
                         : 0u;
    settings_.scale = choices_.scale;
    settings_.root = choices_.root;
    settings_.octaves = choices_.octaves;
    settings_.strength = choices_.strength;
    clip_ = engine::hum_clip(take_, settings_);
    clip_.name = source_.name;
    phase_ = clip_.notes.empty() ? HumPhase::no_notes : HumPhase::notes;
}

engine::ClipId keep_hum_clip(ViewModel& model, HumPreview& preview)
{
    if (!preview.can_keep()) {
        return engine::no_clip;
    }
    auto contents = preview.clip();
    std::vector<std::string> taken;
    for (const auto& c : model.set_clips()) {
        taken.push_back(c.name);
    }
    contents.name = free_clip_name(contents.name, taken);
    const auto id = model.add_clip_as_edit(std::move(contents), track_undo_label("HUM TO CLIP", model.state().selected));
    if (id != engine::no_clip) {
        preview.close();
    }
    return id;
}

// ---------------------------------------------------------------------------
// The words

namespace {

std::string notes_and_bars(const engine::ClipContents& clip, std::uint32_t beats_per_bar)
{
    const std::size_t n = clip.notes.size();
    const std::uint32_t b = engine::bars_holding(clip.beats, beats_per_bar);
    return std::to_string(n) + (n == 1 ? " NOTE" : " NOTES") + " \xc2\xb7 " + std::to_string(b) +
           (b == 1 ? " BAR" : " BARS");
}

} // namespace

std::string hum_status_text(const HumPreview& p)
{
    switch (p.phase()) {
    case HumPhase::closed:
    case HumPhase::sing: break; // sing_status_text
    case HumPhase::nothing: return "NOTHING TO READ";
    case HumPhase::finding: return "FINDING THE NOTES...";
    case HumPhase::notes: return notes_and_bars(p.clip(), p.settings().beats_per_bar);
    case HumPhase::no_notes: return "NO NOTES FOUND";
    }
    return {};
}

std::array<std::string, 2> hum_hint(const HumPreview& p)
{
    if (p.phase() == HumPhase::nothing) {
        return {p.reason(), "SELECT A TRACK WITH A RECORDING, OR LOAD ONE HERE."};
    }
    if (p.phase() != HumPhase::no_notes) {
        return {};
    }
    if (!p.take().notes.empty()) {
        if (p.source().from == HumFrom::sing) {
            return {"THE NOTES ARE OUTSIDE THE CLIP'S BARS.", "TAP AGAIN AND SING FROM BAR 1."};
        }
        return {"THE NOTES ARE OUTSIDE THE CLIP'S BARS.", "MOVE S, OR THE LOOP'S START, TO WHERE BAR 1 IS."};
    }
    return {"IT TAKES ONE VOICE, ONE NOTE AT A TIME: NO CHORDS, NO DRUMS.",
            "HUM OR SING CLOSE TO THE MICROPHONE AND HOLD EACH NOTE A LITTLE."};
}

std::string hum_from_note(const HumPreview& p, const HumTrackSound& selected)
{
    if (!p.is_open() || p.phase() == HumPhase::nothing || p.source().from == HumFrom::sing || p.read_track() == selected.track) {
        return {};
    }
    if (!selected.from.source) {
        return selected.label + " IS SELECTED: " + selected.from.reason;
    }
    return p.read_track() ? selected.label + " IS SELECTED: TAP TRACK SOUND TO READ IT" : std::string{};
}

std::string hum_kept_text(const engine::ClipContents& clip, std::uint32_t beats_per_bar)
{
    return "HUM TO CLIP: " + notes_and_bars(clip, beats_per_bar);
}

// ---------------------------------------------------------------------------
// Layout

Rect hum_panel_bounds(const FrameLayout& f, int height) noexcept
{
    const int top = f.tracks_row.empty() ? f.column.y : f.tracks_row.bottom();
    const int bottom = std::min(height, std::max(f.bottom_row.y, top + hum_panel::min_h));
    return {f.column.x, top, f.column.w, std::max(0, bottom - top)};
}

HumPanelLayout layout_hum_panel(int width, int height, bool sing) noexcept
{
    using namespace hum_panel;
    HumPanelLayout l;
    const int w = std::max(0, width - 2 * pad);
    const int status_w = std::min(w / 2, 300);
    l.title = {pad, pad / 2, w - status_w, header_h};
    l.status = {pad + w - status_w, pad / 2, status_w, header_h};
    // FROM, under the header.
    const int from_y = l.title.bottom() + 2;
    {
        int x = pad + label_w;
        const auto next = [&](int wide) {
            const Rect r{x, from_y, wide, line_h};
            x += wide + gap;
            return r;
        };
        l.from_label = {pad, from_y, label_w, line_h};
        if (sing) {
            l.sing = next(sing_w);
            for (auto& bars : l.sing_bars) {
                bars = next(sing_bars_w);
            }
            x += 2 * gap;
        }
        l.track_sound = next(track_sound_w);
        x += gap;
        l.from_note = {x, from_y, std::max(0, pad + w - x), line_h};
    }
    // From the bottom: the last row, ROOT, SCALE; the roll has the rest.
    int y = height - pad - last_h;
    {
        int x = pad + label_w;
        l.oct_label = {pad, y, label_w, last_h};
        l.oct_down = {x, y, oct_button_w, last_h};
        x += oct_button_w;
        l.oct_value = {x, y, oct_value_w, last_h};
        x += oct_value_w;
        l.oct_up = {x, y, oct_button_w, last_h};
        x += oct_button_w + 3 * gap;
        l.keep = {pad + w - keep_w, y, keep_w, last_h};
        l.again = {l.keep.x - gap - again_w, y, again_w, last_h};
        l.strength = {x, y, std::max(0, l.again.x - 3 * gap - x), last_h};
    }
    // Buttons over the row's width, the last one ending on its edge.
    const auto spread = [&](int at, auto& rects) {
        const int x0 = pad + label_w;
        const int n = static_cast<int>(rects.size());
        const int room = std::max(0, w - label_w + gap);
        for (int i = 0; i < n; ++i) {
            const int left = room * i / n;
            const int right = room * (i + 1) / n - gap;
            rects[static_cast<std::size_t>(i)] = {x0 + left, at, std::max(0, right - left), line_h};
        }
    };
    y -= gap + line_h;
    l.root_label = {pad, y, label_w, line_h};
    spread(y, l.roots);
    y -= gap + line_h;
    l.scale_label = {pad, y, label_w, line_h};
    spread(y, l.scales);
    const int top = from_y + line_h + gap;
    const int h = std::max(0, y - gap - top);
    l.keys = {pad, top, keys_w, h};
    l.roll = {pad + keys_w, top, std::max(0, w - keys_w), h};
    l.settings = {l.roll.x + (l.roll.w - settings_w) / 2, l.roll.bottom() - line_h - 4, settings_w, line_h};
    return l;
}

HumRoll hum_roll(const HumPreview& p, const Rect& roll)
{
    HumRoll out;
    if (roll.empty() || !p.is_open()) {
        return out;
    }
    const auto& clip = p.clip();
    const auto& set = p.settings();
    // The notes' range with a row around it, at least an octave (C to C).
    int lo = 60;
    int hi = 72;
    if (!clip.notes.empty()) {
        const auto [a, b] = std::minmax_element(clip.notes.begin(), clip.notes.end(),
                                                [](const auto& x, const auto& y) { return x.pitch < y.pitch; });
        lo = a->pitch - 1;
        hi = b->pitch + 1;
        while (hi - lo < 12) {
            ++hi;
            if (hi - lo < 12) {
                --lo;
            }
        }
    }
    const double row_h = static_cast<double>(roll.h) / (hi - lo + 1);
    // The top of a pitch's row.
    const auto y_of = [&](double note) { return roll.y + static_cast<int>(std::lround((hi - note) * row_h)); };
    for (int note = hi; note >= lo; --note) {
        HumRoll::Row r;
        r.note = note;
        r.r = {roll.x, y_of(note), roll.w, y_of(note - 1) - y_of(note)};
        r.in_scale = engine::in_hum_scale(set.scale, set.root, note);
        r.root = set.scale != HumScale::off && pitch_class(note) == static_cast<int>(set.root);
        r.named = row_h >= 11.0 || pitch_class(note) == 0;
        out.rows.push_back(r);
    }
    const double length = std::max(1.0, static_cast<double>(clip.length_ticks()));
    const auto x_of = [&](double tick) {
        return roll.x + static_cast<int>(std::lround(std::clamp(tick / length, 0.0, 1.0) * roll.w));
    };
    const std::uint32_t per_bar = std::max(1u, set.beats_per_bar);
    const bool beats_fit = clip.beats > 0 && roll.w / static_cast<int>(clip.beats) >= 8;
    for (std::uint32_t b = 0; b <= clip.beats; ++b) {
        const bool bar = b % per_bar == 0;
        if (bar || beats_fit) {
            const double tick = static_cast<double>(b) * static_cast<double>(engine::ticks_per_beat);
            out.lines.push_back({std::min(x_of(tick), roll.right() - 1), bar});
        }
    }
    const double per_second = set.tempo_bpm / 60.0 * static_cast<double>(engine::ticks_per_beat);
    for (const auto& n : p.take().notes) {
        const double a = (n.start - set.bar_one_seconds) * per_second;
        const double b = (n.end - set.bar_one_seconds) * per_second;
        const double pitch = n.pitch + 12.0 * set.octaves;
        const int top = std::max(roll.y, y_of(pitch));
        const int bottom = std::min(roll.bottom(), y_of(pitch - 1.0));
        if (b <= 0.0 || a >= length || bottom <= top) {
            continue;
        }
        const int x = x_of(a);
        out.sung.push_back({{x, top, std::max(2, x_of(b) - x), bottom - top}, static_cast<int>(std::lround(pitch))});
    }
    for (const auto& n : clip.notes) {
        const int x = x_of(static_cast<double>(n.start));
        const int end = x_of(static_cast<double>(n.start) + static_cast<double>(n.length));
        const int top = y_of(n.pitch);
        out.notes.push_back({{x, top, std::max(3, end - x - 1), std::max(2, y_of(n.pitch - 1.0) - top)}, n.pitch});
    }
    return out;
}

// ---------------------------------------------------------------------------
// MIDI learn

namespace {

constexpr std::array<std::string_view, hum_ctl_count> action_names{"hum_scale",    "hum_root", "hum_oct",
                                                                   "hum_strength", "hum_keep", "hum_again",
                                                                   "hum_track_sound", "hum_sing", "hum_bars_1",
                                                                   "hum_bars_2", "hum_bars_4", "hum_bars_8"};

Rect around(const Rect& a, const Rect& b) noexcept
{
    const int x = std::min(a.x, b.x);
    const int y = std::min(a.y, b.y);
    return {x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
}

} // namespace

std::string_view hum_action_name(HumCtl ctl) noexcept
{
    return action_names[std::min(static_cast<std::size_t>(ctl), hum_ctl_count - 1)];
}

std::uint32_t hum_ctl_bars(HumCtl ctl) noexcept
{
    switch (ctl) {
    case HumCtl::bars_1: return 1;
    case HumCtl::bars_2: return 2;
    case HumCtl::bars_4: return 4;
    case HumCtl::bars_8: return 8;
    default: return 0;
    }
}

std::optional<HumCtl> parse_hum_action(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < action_names.size(); ++i) {
        if (action_names[i] == name) {
            return static_cast<HumCtl>(i);
        }
    }
    return std::nullopt;
}

bool is_hum_value_action(std::string_view name) noexcept
{
    const auto c = parse_hum_action(name);
    return c && (*c == HumCtl::scale || *c == HumCtl::root || *c == HumCtl::oct || *c == HumCtl::strength);
}

HumChoices with_hum_value(HumChoices c, HumCtl ctl, float normal) noexcept
{
    const double v = std::isfinite(normal) ? std::clamp(static_cast<double>(normal), 0.0, 1.0) : 0.0;
    switch (ctl) {
    case HumCtl::scale:
        c.scale = static_cast<HumScale>(std::lround(v * static_cast<double>(engine::hum_scale_count - 1)));
        break;
    case HumCtl::root: c.root = static_cast<std::uint32_t>(std::lround(v * 11.0)); break;
    case HumCtl::oct: c.octaves = static_cast<int>(std::lround(v * 2.0 * hum_oct_max)) - hum_oct_max; break;
    case HumCtl::strength: c.strength = std::round(v * 100.0) / 100.0; break;
    case HumCtl::keep:
    case HumCtl::again:
    case HumCtl::track_sound:
    case HumCtl::sing:
    case HumCtl::bars_1:
    case HumCtl::bars_2:
    case HumCtl::bars_4:
    case HumCtl::bars_8:
    case HumCtl::count: break;
    }
    return c;
}

std::size_t drop_hum_to_clip_actions(engine::Mapping& mapping)
{
    return std::erase_if(mapping.bindings, [](const engine::Binding& b) {
        return b.action.type == engine::ActionType::app && b.action.app == "shape_hum_to_clip";
    });
}

Rect hum_ctl_rect(const HumPanelLayout& l, HumCtl ctl) noexcept
{
    switch (ctl) {
    case HumCtl::scale: return around(l.scales.front(), l.scales.back());
    case HumCtl::root: return around(l.roots.front(), l.roots.back());
    case HumCtl::oct: return around(l.oct_down, l.oct_up);
    case HumCtl::strength: return l.strength;
    case HumCtl::keep: return l.keep;
    case HumCtl::again: return l.again;
    case HumCtl::track_sound: return l.track_sound;
    case HumCtl::sing: return l.sing;
    case HumCtl::bars_1: return l.sing_bars[0];
    case HumCtl::bars_2: return l.sing_bars[1];
    case HumCtl::bars_4: return l.sing_bars[2];
    case HumCtl::bars_8: return l.sing_bars[3];
    case HumCtl::count: break;
    }
    return {};
}

std::optional<HumCtl> hum_ctl_at(const HumPanelLayout& l, int x, int y) noexcept
{
    for (std::size_t i = 0; i < hum_ctl_count; ++i) {
        const auto c = static_cast<HumCtl>(i);
        const Rect r = hum_ctl_rect(l, c);
        if (x >= r.x && x < r.right() && y >= r.y && y < r.bottom()) {
            return c;
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// The demo

std::optional<HumDemo> parse_hum_demo(std::string_view name) noexcept
{
    using S = HumDemo::State;
    if (name == "notes") {
        return HumDemo{S::notes};
    }
    if (name == "minor") {
        return HumDemo{S::minor};
    }
    if (name == "none") {
        return HumDemo{S::none};
    }
    if (name == "finding") {
        return HumDemo{S::finding};
    }
    if (name == "track") {
        return HumDemo{S::track};
    }
    if (name == "sing") {
        return HumDemo{S::sing};
    }
    if (name == "ready") {
        return HumDemo{S::ready};
    }
    if (name == "waiting") {
        return HumDemo{S::waiting};
    }
    if (name == "recording") {
        return HumDemo{S::recording};
    }
    return std::nullopt;
}

HumChoices demo_hum_choices(const HumDemo& demo) noexcept
{
    HumChoices c;
    if (demo.state == HumDemo::State::minor) {
        c = {HumScale::minor, 9, 1, 0.6};
    }
    return c;
}

HumSource demo_hum_source(const HumDemo& demo)
{
    // 2 bars at 120, a made-up line around A: a little late, a little off,
    // with vibrato, over breath. "none": the breath alone.
    struct Note {
        double at, length, pitch; // beats, beats, MIDI
    };
    constexpr std::array<Note, 9> line{{{0.04, 0.80, 57.15},
                                        {1.05, 0.40, 60.20},
                                        {1.55, 0.42, 62.10},
                                        {2.06, 0.85, 63.70},
                                        {3.10, 0.80, 62.20},
                                        {4.03, 0.75, 60.10},
                                        {5.06, 0.42, 59.40},
                                        {5.58, 0.40, 60.20},
                                        {6.05, 1.70, 57.10}}};
    constexpr double two_pi = 2.0 * std::numbers::pi;
    constexpr double rate = 48000.0;
    constexpr double beat = 0.5; // seconds
    std::vector<float> x(static_cast<std::size_t>(8.0 * beat * rate));
    std::uint32_t seed = 1;
    double phase = 0.0; // turns
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        seed = seed * 1664525u + 1013904223u;
        double v = 0.002 * (static_cast<double>(seed >> 8) / 8388608.0 - 1.0);
        for (const Note& n : line) {
            const double in = t - n.at * beat;
            const double left = n.length * beat - in;
            if (demo.state == HumDemo::State::none || in < 0.0 || left <= 0.0) {
                continue;
            }
            const double pitch = n.pitch + 0.2 * std::sin(two_pi * 5.5 * t) * std::min(1.0, in / 0.3);
            phase += 440.0 * std::exp2((pitch - 69.0) / 12.0) / rate;
            phase -= std::floor(phase);
            const double gain = 0.25 * std::clamp(std::min(in / 0.02, left / 0.04), 0.0, 1.0);
            for (int k = 1; k <= 6; ++k) {
                v += gain / k * std::sin(two_pi * k * phase);
            }
        }
        x[i] = static_cast<float>(v);
    }
    HumSource s;
    s.sound = engine::Sample::make_mono(rate, x);
    s.end = s.sound->frames();
    s.name = "VOX HOOK";
    s.tempo_bpm = 120.0;
    s.beats = 8.0;
    return s;
}

} // namespace pun::ui
