// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/sound_in.hpp>

#include <pun/engine/take.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/shape_controls.hpp> // osc_wave_name (issue #169)
#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace pun::ui {

namespace {

std::string fixed(double v, int decimals)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

// The checklist's SHAPED line: the time mode and the trim snap it brings
// (SHAPE's sound_snap: ZERO-X in SECONDS, 1/16 otherwise).
std::string shaped_text(const LoadInfo& l)
{
    switch (l.mode) {
    case engine::TimeMode::speed: {
        std::string x = fixed(l.speed, 3);
        while (x.back() == '0') {
            x.pop_back();
        }
        if (x.back() == '.') {
            x.pop_back();
        }
        return "SHAPED: SPEED X" + x + ", SNAP 1/16";
    }
    case engine::TimeMode::bars: return "SHAPED: BARS, SNAP 1/16";
    case engine::TimeMode::seconds: break;
    }
    return "SHAPED: SECONDS, ZERO-X";
}

bool holds_sound_in(SoundInPhase p) noexcept
{
    return p == SoundInPhase::loading || p == SoundInPhase::analyzing || p == SoundInPhase::loaded;
}

} // namespace

// ---------------------------------------------------------------------------
// SoundIn

void SoundIn::enter(SoundInTrack& t, SoundInPhase phase, double now_ms) noexcept
{
    t.phase = phase;
    t.since_ms = now_ms;
}

bool SoundIn::update(const ViewState& state, double now_ms)
{
    bool changed = false;
    for (std::size_t i = 0; i < max_tracks; ++i) {
        const TrackView& v = state.tracks[i];
        SoundInTrack& t = tracks_[i];
        if (!primed_) {
            kept_seen_[i] = v.takes_kept;
            nothing_seen_[i] = v.takes_nothing;
            continue;
        }
        const SoundInPhase before = t.phase;
        const std::string error_before = t.error;

        // REC running (issue #98) shows over a KEEP armed beside it; each
        // ends without a result yet back to LISTENING.
        const SoundInPhase taking = v.take_recording ? SoundInPhase::recording
                                    : v.take_armed   ? SoundInPhase::armed
                                                     : SoundInPhase::listening;
        if (taking != SoundInPhase::listening && t.phase != SoundInPhase::loading) {
            if (t.phase != taking) {
                enter(t, taking, now_ms);
                t.error.clear();
            }
        } else if ((t.phase == SoundInPhase::armed || t.phase == SoundInPhase::recording) && taking != t.phase) {
            enter(t, SoundInPhase::listening, now_ms);
        }

        // Take results (the take event disarms too).
        // Issue #295 (ADR 0337): a kept take with a silent side plays the
        // other on both: the message slot says so, either way it shows.
        if (v.takes_kept != kept_seen_[i]) {
            if (auto text = one_side_silent_text(v.last_take_channels); !text.empty()) {
                auto& m = messages_.emplace_back();
                m.text = std::move(text);
                m.kind = MessageKind::info;
            }
        }
        if (v.takes_kept != kept_seen_[i] && v.last_take_over_sound && !holds_sound_in(t.phase)) {
            // A new A or B over a sound while SHAPE shows (its REC / KEEP,
            // issue #102, ADR 0127): SHAPE stays, no ANALYZING... screen change.
            kept_seen_[i] = v.takes_kept;
            ++t.serial; // a load still on its way is stale now
            if (t.phase == SoundInPhase::nothing_to_keep) {
                enter(t, SoundInPhase::listening, now_ms);
            }
        } else if (v.takes_kept != kept_seen_[i]) {
            kept_seen_[i] = v.takes_kept;
            ++t.serial; // a load still on its way is stale now
            t.load = LoadInfo{};
            t.load.origin = LoadOrigin::take;
            t.load.bars = static_cast<double>(v.last_take_bars);
            const double rate = state.take_length.sample_rate > 0.0 ? state.take_length.sample_rate : 48000.0;
            t.load.seconds = static_cast<double>(v.last_take_frames) / rate;
            t.load.capped = v.last_take_bars == 0 && v.take_rec_capped;
            t.key_at = v.key_events_at_take;
            t.error.clear();
            enter(t, SoundInPhase::analyzing, now_ms);
        } else if (v.takes_nothing != nothing_seen_[i]) {
            nothing_seen_[i] = v.takes_nothing;
            enter(t, SoundInPhase::nothing_to_keep, now_ms);
            if (v.has_sound) {
                // SHAPE shows, not SOUND IN: the message slot says it (ADR 0127).
                // Assigned into place: a push_back of the temporary makes GCC 13 at -O3
                // warn falsely (-Warray-bounds) in the inlined string move.
                messages_.emplace_back().text = shape_nothing_to_keep_text(v);
            }
        }
        if (v.take_lost && taking == SoundInPhase::listening && t.phase != SoundInPhase::take_lost &&
            !holds_sound_in(t.phase)) {
            enter(t, SoundInPhase::take_lost, now_ms);
        } else if (t.phase == SoundInPhase::take_lost && !v.take_lost) {
            enter(t, taking, now_ms);
        }

        // ANALYZING... ends at the first key event after it began that is not
        // analysing (or, when the analysis finished before the take's event
        // arrived, once it has shown a moment); then LOADED, then SHAPE.
        if (t.phase == SoundInPhase::analyzing) {
            const double shown = now_ms - t.since_ms;
            const bool landed = !v.key_analyzing && (v.key_events > t.key_at || shown >= 250.0);
            if ((landed && shown >= sound_in::analyzing_min_ms) || shown >= sound_in::analyzing_timeout_ms) {
                enter(t, SoundInPhase::loaded, now_ms);
            }
        } else if (t.phase == SoundInPhase::loaded && now_ms - t.since_ms >= sound_in::loaded_hold_ms) {
            enter(t, SoundInPhase::listening, now_ms);
        }
        changed = changed || t.phase != before || t.error != error_before;
    }
    primed_ = true;
    return changed;
}

void SoundIn::action(std::size_t track)
{
    if (track >= max_tracks) {
        return;
    }
    SoundInTrack& t = tracks_[track];
    t.error.clear();
    if (t.phase == SoundInPhase::nothing_to_keep) {
        t.phase = SoundInPhase::listening;
    }
}

std::uint32_t SoundIn::load_started(std::size_t track, LoadOrigin origin, std::string name, double now_ms)
{
    if (track >= max_tracks) {
        return 0;
    }
    SoundInTrack& t = tracks_[track];
    t.error.clear();
    t.load = LoadInfo{};
    t.load.origin = origin;
    t.load.name = std::move(name);
    enter(t, SoundInPhase::loading, now_ms);
    return ++t.serial;
}

bool SoundIn::current(std::size_t track, std::uint32_t serial) const noexcept
{
    return track < max_tracks && tracks_[track].serial == serial;
}

void SoundIn::osc_made(std::size_t track, double now_ms)
{
    if (track >= max_tracks) {
        return;
    }
    SoundInTrack& t = tracks_[track];
    ++t.serial;
    t.error.clear();
    if (holds_sound_in(t.phase) || t.phase == SoundInPhase::nothing_to_keep || t.phase == SoundInPhase::take_lost) {
        enter(t, SoundInPhase::listening, now_ms);
    }
}

void SoundIn::load_done(std::size_t track, std::uint32_t serial, LoadInfo info, const ViewState& state, double now_ms)
{
    if (!current(track, serial)) {
        return;
    }
    SoundInTrack& t = tracks_[track];
    t.load = std::move(info);
    t.key_at = state.tracks[track].key_events; // the publish's key events are still queued
    enter(t, SoundInPhase::analyzing, now_ms);
}

void SoundIn::load_failed(std::size_t track, std::uint32_t serial, std::string error, double now_ms)
{
    if (!current(track, serial)) {
        return;
    }
    SoundInTrack& t = tracks_[track];
    t.error = std::move(error);
    enter(t, SoundInPhase::listening, now_ms); // the track keeps its sound (or none)
}

const SoundInTrack& SoundIn::track(std::size_t track) const noexcept
{
    static const SoundInTrack none{};
    return track < max_tracks ? tracks_[track] : none;
}

bool SoundIn::shows_sound_in(const ViewState& state, std::size_t track) const noexcept
{
    if (track >= max_tracks) {
        return true;
    }
    return !state.tracks[track].has_sound || holds_sound_in(tracks_[track].phase);
}

void SoundIn::force(std::size_t track, SoundInPhase phase, LoadInfo info, std::string error, double now_ms)
{
    if (track >= max_tracks) {
        return;
    }
    SoundInTrack& t = tracks_[track];
    t.load = std::move(info);
    t.error = std::move(error);
    t.key_at = 0xFFFFFFFFu;
    enter(t, phase, now_ms + 1.0e12); // held: no timed step moves it on
}

std::string shape_nothing_to_keep_text(const TrackView& track)
{
    return track.source.live() ? "NOTHING TO KEEP: SILENCE" : "NOTHING TO KEEP: NO SOURCE";
}

std::string one_side_silent_text(std::uint8_t channels)
{
    switch (static_cast<engine::SoundChannels>(channels)) {
    case engine::SoundChannels::left: return "ONE SIDE SILENT: PLAYING L ON BOTH";
    case engine::SoundChannels::right: return "ONE SIDE SILENT: PLAYING R ON BOTH";
    default: return {};
    }
}

// ---------------------------------------------------------------------------
// Text

std::string root_text(const TrackView& t)
{
    if (t.has_sound && t.osc_wave != engine::OscWave::none) {
        return "OSC " + std::string(osc_wave_name(t.osc_wave)) + ": NO ROOT"; // issue #169
    }
    if (t.has_sound && t.speech) {
        return "SPEECH: TYPE ITS WORDS IN SHAPE"; // issue #353
    }
    if (t.has_sound && t.keymap) {
        return "KEYMAP: A ROOT PER ZONE"; // issue #199
    }
    if (t.root_origin == engine::RootOrigin::unknown) {
        return "ROOT UNKNOWN: C3 = ORIGINAL PITCH"; // ADR 0150
    }
    // The root in effect plays the sound in tune: its cents (the sound's
    // pitch above the note) are what detection found.
    const int cents = static_cast<int>(std::lround(t.root_cents));
    char c[16];
    std::snprintf(c, sizeof c, "%+03d", cents);
    std::string s = "ROOT " + note_name(t.root_note) + " " + c + " CT";
    switch (t.root_origin) {
    case engine::RootOrigin::detected: s += " (DETECTED)"; break;
    case engine::RootOrigin::by_hand: s += " (BY HAND)"; break;
    case engine::RootOrigin::given: s += " (GIVEN)"; break;
    case engine::RootOrigin::unknown: break;
    }
    return s;
}

std::string level_db_text(float peak)
{
    if (!(peak > 0.0f)) {
        return "-INF";
    }
    const double db = 20.0 * std::log10(static_cast<double>(peak));
    if (db < -99.9) {
        return "-INF";
    }
    if (db >= 0.05) {
        return "+" + fixed(db, 1);
    }
    return db > -0.05 ? "0.0" : fixed(db, 1);
}

float level_fraction(float peak) noexcept
{
    if (!(peak > 0.0f)) {
        return 0.0f;
    }
    const float db = 20.0f * std::log10(peak);
    return std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
}

std::string_view mark_text(StepMark mark) noexcept
{
    switch (mark) {
    case StepMark::done: return "[X]";
    case StepMark::running: return "[>]";
    case StepMark::waiting: return "[ ]";
    }
    return "[ ]";
}

std::vector<ChecklistStep> checklist(const SoundInTrack& s, const TrackView& track)
{
    std::vector<ChecklistStep> steps;
    const auto& l = s.load;
    const bool key_done = s.phase == SoundInPhase::loaded;
    switch (l.origin) {
    case LoadOrigin::take:
        if (l.bars > 0.0) {
            const int n = static_cast<int>(std::lround(l.bars));
            steps.push_back({StepMark::done, "KEPT " + std::to_string(n) + (n == 1 ? " BAR" : " BARS")});
        } else { // a REC take (issue #98): free length
            steps.push_back({StepMark::done, "RECORDED " + fixed(l.seconds, 2) + " S" +
                                                 (l.capped ? " (STOPPED AT THE 30 S LIMIT)" : "")});
        }
        steps.push_back({StepMark::done, shaped_text(l)}); // ADR 0148
        break;
    case LoadOrigin::recent:
        steps.push_back({StepMark::done, "READ " + bars_text(l.bars)});
        if (l.converted) {
            steps.push_back({StepMark::done, "CONVERTED FROM " + fixed(l.file_rate / 1000.0, 1) + " KHZ"});
        }
        steps.push_back({StepMark::done, shaped_text(l)}); // ADR 0148
        break;
    case LoadOrigin::file: {
        std::string read = "READ " + l.format;
        if (l.bits > 0) {
            read += " " + std::to_string(l.bits) + "-BIT";
        }
        read += ", " + fixed(l.seconds, 2) + " S";
        steps.push_back({StepMark::done, read});
        if (l.converted) {
            steps.push_back({StepMark::done, "CONVERTED FROM " + fixed(l.file_rate / 1000.0, 1) + " KHZ"});
        }
        steps.push_back({StepMark::done, shaped_text(l)}); // ADR 0149
        break;
    }
    }
    steps.push_back({key_done ? StepMark::done : StepMark::running,
                     key_done ? (track.root_origin == engine::RootOrigin::unknown ? "KEY: UNKNOWN" : "KEY: " + note_name(track.root_note))
                              : "KEY"});
    return steps;
}

double take_rec_elapsed(const ViewState& state, std::size_t track) noexcept
{
    if (track >= max_tracks || !state.tracks[track].take_recording) {
        return 0.0;
    }
    const double rate = state.take_length.sample_rate > 0.0 ? state.take_length.sample_rate : 48000.0;
    const double s = static_cast<double>(state.engine_time - state.tracks[track].take_rec_start) / rate;
    return std::clamp(s, 0.0, state.take_length.limit_seconds);
}

void note_input_refused(SoundInText& text, const engine::TrackSource& source, bool refused)
{
    if (!refused || source.kind != engine::SourceKind::input) {
        return;
    }
    text.status = std::string(input_refused_status);
    text.error = std::string(input_refused_text);
}

std::string rec_elapsed_text(double seconds)
{
    const double tenths = std::floor(std::max(0.0, seconds) * 10.0 + 1e-6) / 10.0;
    return fixed(tenths, 1) + " S";
}

std::string rec_left_text(double seconds)
{
    const double tenths = std::ceil(std::max(0.0, seconds) * 10.0 - 1e-6) / 10.0;
    return fixed(tenths, 1) + " S LEFT";
}

SoundInText sound_in_text(const SoundInTrack& s, const TrackView& t, const TakeLengthView& lengths, int input_channels,
                          std::uint32_t beats_per_bar, double rec_elapsed_s)
{
    SoundInText out;
    const bool live = t.source.live();
    const bool lost = source_lost(t.source, input_channels);
    const std::string src = source_text(t.source);
    const auto bars_word = [](std::uint32_t n) { return std::to_string(n) + (n == 1 ? " BAR" : " BARS"); };

    // REC (issue #98, ADR 0121).
    out.rec_title = "REC";
    out.rec_line = live ? std::string("TAP: START. AGAIN: KEEP IT")
                        : "NO SOURCE: REC KEEPS NOTHING";
    out.recording = t.take_recording;
    if (out.recording) {
        const double limit = std::max(0.1, lengths.limit_seconds);
        const double left = std::max(0.0, limit - rec_elapsed_s);
        out.rec_elapsed = rec_elapsed_text(rec_elapsed_s);
        out.rec_left = rec_left_text(left);
        out.rec_fraction = static_cast<float>(std::clamp(rec_elapsed_s / limit, 0.0, 1.0));
        out.near_cap = left <= sound_in::near_cap_seconds;
        out.rec_line = out.near_cap ? "STOPS AT " + fixed(limit, 0) + " S" : "TAP: STOP AND KEEP";
    }

    // KEEP 1 / 2 / 4 BARS: as 0021's STOP. take_lengths' first three are 1, 2, 4.
    for (std::size_t i = 0; i < out.keep.size(); ++i) {
        KeepTileText& k = out.keep[i];
        k.bars = sound_in::keep_bars[i];
        k.label = bars_word(k.bars);
        k.fits = lengths.fits[i];
        k.armed = t.take_armed && t.take_bars == k.bars;
        if (!k.fits) {
            out.keep_reason = lengths.reasons[i];
        }
    }
    if (t.take_armed) {
        out.armed = true;
        out.beats = static_cast<int>(std::max(t.take_beats_left, std::max(1u, beats_per_bar)));
        out.beats_lit = static_cast<int>(t.take_beats_left);
    }

    switch (s.phase) {
    case SoundInPhase::recording:
        out.status = "RECORDING ON " + src + ": TAP REC TO STOP AND KEEP";
        if (t.take_armed) {
            out.status += ". " + bars_word(t.take_bars) + " KEPT AT THE BAR LINE";
        }
        break;
    case SoundInPhase::armed:
        out.status = "ARMED: KEEPS THE LAST " + bars_word(t.take_bars) + " AT THE BAR LINE. TAP AGAIN: KEEP NOW";
        break;
    case SoundInPhase::nothing_to_keep:
        out.status = "NOTHING TO KEEP: SILENCE. STILL LISTENING" + (src.empty() ? std::string() : " ON " + src);
        break;
    case SoundInPhase::take_lost:
        out.status = live ? "LISTENING ON " + src : "NO SOURCE";
        out.error = "TAKE LOST: IT COULD NOT BE COPIED IN TIME. REC OR KEEP AGAIN";
        break;
    case SoundInPhase::loading:
        out.status = "LOADING " + s.load.name + "...";
        break;
    case SoundInPhase::analyzing:
        out.status = "ANALYZING...";
        out.steps = checklist(s, t);
        break;
    case SoundInPhase::loaded:
        out.status = "LOADED  " + root_text(t);
        out.steps = checklist(s, t);
        break;
    case SoundInPhase::listening:
        if (!live) {
            out.status = "NO SOURCE: PICK ONE TO LISTEN, OR LOAD";
        } else if (lost) {
            out.status = "NO SIGNAL: " + src + " IS NOT ON THE DEVICE";
            out.status_lavender = true;
        } else {
            out.status = "LISTENING ON " + src + ": THE LAST 30 S, ALWAYS";
        }
        break;
    }
    if (out.error.empty()) {
        out.error = s.error;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Layout

SoundInLayout layout_sound_in(int width, int height) noexcept
{
    using namespace sound_in;
    SoundInLayout l;
    const int w = std::max(0, width - 2 * pad);
    int y = pad;
    l.header = {pad, y, w, 22};
    y += 22 + 4;

    // The control row: source, monitor, level, SOUNDS... (issue #182), SPEECH
    // (issue #353), OSC (issue #169), LOAD.
    const int fixed_w = source_w + monitor_w + sounds_w + speech_w + osc_w + load_w + 6 * gap;
    int x = pad;
    l.source = {x, y, source_w, row_h};
    x += source_w + gap;
    l.monitor = {x, y, monitor_w, row_h};
    x += monitor_w + gap;
    l.level = {x, y, std::max(0, w - fixed_w), row_h};
    l.load = {pad + w - load_w, y, load_w, row_h};
    l.osc = {l.load.x - gap - osc_w, y, osc_w, row_h};
    l.speech = {l.osc.x - gap - speech_w, y, speech_w, row_h};
    l.sounds = {l.speech.x - gap - sounds_w, y, sounds_w, row_h};
    y += row_h + 8;

    // The big row (issue #98): REC, then KEEP 1 / 2 / 4 BARS on the right,
    // as tall, taking what is left between the minimum and maximum, above
    // the KEEPs' reason line, the status and the error lines.
    const int below = reason_h + 2 + status_h + error_h + 4;
    const int room = std::max(0, height - pad - y - below);
    const int big_h = std::clamp(room, std::min(rec_min_h, room), rec_max_h);
    const int keep_w = std::clamp((w - 3 * keep_gap) * 16 / 100, keep_min_w, keep_max_w);
    const int keeps_w = 3 * keep_w + 3 * keep_gap;
    l.rec = {pad, y, std::max(0, w - keeps_w), big_h};
    for (std::size_t i = 0; i < l.keep.size(); ++i) {
        l.keep[i] = {l.rec.right() + keep_gap + static_cast<int>(i) * (keep_w + keep_gap), y, keep_w, big_h};
    }
    y += big_h + 2;
    l.reason = {l.keep[0].x, y, std::max(0, l.keep[2].right() - l.keep[0].x), reason_h};
    y += reason_h + 2;
    l.status = {pad, y, w, status_h};
    y += status_h;
    l.error = {pad, y, w, error_h};
    y += error_h + 4;
    l.hint = {pad, y, w, std::max(0, height - pad - y)};
    return l;
}

// ---------------------------------------------------------------------------
// RECENT SOUNDS

std::string when_text(std::int64_t kept, std::int64_t now)
{
    const std::int64_t s = std::max<std::int64_t>(0, (now - kept) / 1000);
    if (s < 60) {
        return "JUST NOW";
    }
    if (s < 3600) {
        return std::to_string(s / 60) + " MIN AGO";
    }
    if (s < 86400) {
        return std::to_string(s / 3600) + " H AGO";
    }
    if (s < 14 * 86400) {
        return std::to_string(s / 86400) + " D AGO";
    }
    const std::time_t t = static_cast<std::time_t>(kept / 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[40]; // room for any int fields (GCC checks the worst case)
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return buf;
}

std::string bars_text(double bars)
{
    return fixed(bars, 2) + " BARS";
}

RecentLayout layout_recent(int width, int height) noexcept
{
    using namespace recent;
    const int full = width;
    width = std::max(0, width - hum_w - pad);
    RecentLayout l;
    const bool header = height >= header_h + row_h + 2 * pad;
    int y = pad;
    if (header) {
        l.header = {pad, y, std::max(0, full - 2 * pad), header_h};
        y += header_h;
    } else {
        y = std::max(0, (height - row_h) / 2);
    }
    const int rows_h = std::max(row_h, height - y - pad);
    const bool stacked = rows_h >= 2 * row_h;
    const int arrows = stacked ? arrows_w : 2 * arrows_w;
    l.rows = {pad, y, std::max(0, width - 2 * pad - arrows - pad), rows_h};
    l.visible = std::max(1, rows_h / row_h);
    const int ax = l.rows.right() + pad;
    if (stacked) {
        const int half = (rows_h - 4) / 2;
        l.up = {ax, y, arrows_w, half};
        l.down = {ax, y + rows_h - half, arrows_w, half};
    } else {
        l.up = {ax, y, arrows_w - 4, row_h};
        l.down = {ax + arrows_w, y, arrows_w - 4, row_h};
    }
    l.hum = {full - pad - hum_w, y, hum_w, std::min(rows_h, stacked ? 120 : row_h)};
    // Columns: when on the right, root before it, bars before that.
    l.col_when = std::max(0, l.rows.w - 150);
    l.col_root = std::max(0, l.col_when - 70);
    l.col_bars = std::max(0, l.col_root - 130);
    return l;
}

void RecentList::set_rows(std::vector<RecentRow> rows)
{
    rows_ = std::move(rows);
    if (highlight_ && *highlight_ >= count()) {
        highlight_ = count() - 1;
    }
    if (offset_ >= count()) {
        offset_ = count() - 1;
    }
    ++serial_;
}

void RecentList::clamp(int visible) noexcept
{
    const std::size_t v = static_cast<std::size_t>(std::max(1, visible));
    const std::size_t max_offset = count() > v ? count() - v : 0;
    offset_ = std::min(offset_, max_offset);
}

bool RecentList::scroll(int rows, int visible) noexcept
{
    const std::size_t before = offset_;
    const auto target = static_cast<long long>(offset_) + rows;
    offset_ = static_cast<std::size_t>(std::max(0LL, target));
    clamp(visible);
    if (offset_ != before) {
        ++serial_;
    }
    return offset_ != before;
}

void RecentList::set_offset(std::size_t offset, int visible) noexcept
{
    offset_ = offset;
    clamp(visible);
    ++serial_;
}

std::optional<std::size_t> RecentList::item_in_slot(int slot) const noexcept
{
    if (slot < 0) {
        return std::nullopt;
    }
    const std::size_t item = offset_ + static_cast<std::size_t>(slot);
    return item < count() ? std::optional<std::size_t>(item) : std::nullopt;
}

void RecentList::move_highlight(int direction, int visible) noexcept
{
    std::size_t h = 0;
    if (highlight_) {
        const auto target = static_cast<long long>(*highlight_) + direction;
        h = static_cast<std::size_t>(std::clamp(target, 0LL, static_cast<long long>(count()) - 1));
    }
    highlight_ = h;
    const std::size_t v = static_cast<std::size_t>(std::max(1, visible));
    if (h < offset_) {
        offset_ = h;
    } else if (h >= offset_ + v) {
        offset_ = h + 1 - v;
    }
    clamp(visible);
    ++serial_;
}

// ---------------------------------------------------------------------------
// Actions

std::string sound_action_name(const SoundAction& a)
{
    switch (a.kind) {
    case SoundActionKind::rec: return "sound_rec";
    case SoundActionKind::keep: return "sound_keep_" + std::to_string(a.n);
    case SoundActionKind::source: return "sound_source";
    case SoundActionKind::monitor: return "sound_monitor";
    case SoundActionKind::load: return "sound_load";
    case SoundActionKind::recent_prev: return "recent_prev";
    case SoundActionKind::recent_next: return "recent_next";
    case SoundActionKind::recent_load: return "recent_load";
    case SoundActionKind::open_file: return "recent_open_file";
    case SoundActionKind::osc: return "sound_osc";
    case SoundActionKind::speech: return "sound_speech"; // issue #353
    case SoundActionKind::sounds: return "sound_sounds"; // issue #182
    case SoundActionKind::sounds_prev: return "sound_sounds_prev";
    case SoundActionKind::sounds_next: return "sound_sounds_next";
    case SoundActionKind::sounds_mine: return "sound_sounds_mine"; // issue #195
    case SoundActionKind::sounds_import: return "sound_sounds_import"; // issue #199
    case SoundActionKind::sounds_instruments: return "sound_sounds_instruments"; // issue #245
    case SoundActionKind::sounds_install_pack: return "sound_sounds_install_pack";
    case SoundActionKind::sounds_get_voices: return "sound_sounds_get_voices"; // issue #394
    case SoundActionKind::sounds_pack: return "sound_sounds_pack_" + a.pack; // issue #253
    }
    return {};
}

std::optional<SoundAction> parse_sound_action(std::string_view name)
{
    using K = SoundActionKind;
    struct Fixed {
        std::string_view name;
        K kind;
    };
    static constexpr Fixed fixed_names[] = {
        {"sound_rec", K::rec},            {"sound_source", K::source},     {"sound_monitor", K::monitor},
        {"sound_load", K::load},          {"recent_prev", K::recent_prev}, {"recent_next", K::recent_next},
        {"recent_load", K::recent_load},  {"recent_open_file", K::open_file}, {"sound_osc", K::osc},
        {"sound_speech", K::speech},
        {"sound_sounds", K::sounds}, {"sound_sounds_prev", K::sounds_prev}, {"sound_sounds_next", K::sounds_next},
        {"sound_sounds_mine", K::sounds_mine}, {"sound_sounds_import", K::sounds_import},
        {"sound_sounds_instruments", K::sounds_instruments}, {"sound_sounds_install_pack", K::sounds_install_pack},
        {"sound_sounds_get_voices", K::sounds_get_voices},
    };
    for (const auto& f : fixed_names) {
        if (name == f.name) {
            return SoundAction{f.kind, 0};
        }
    }
    // Issue #253: a pack's tab, by its key.
    if (constexpr std::string_view pack_prefix = "sound_sounds_pack_"; name.starts_with(pack_prefix)) {
        if (name.size() == pack_prefix.size()) {
            return std::nullopt;
        }
        return SoundAction{K::sounds_pack, 0, std::string(name.substr(pack_prefix.size()))};
    }
    if (name == "sound_stop") {
        return SoundAction{K::keep, 4}; // before issue #98: STOP kept 4 bars by default
    }
    for (const std::string_view prefix : {std::string_view("sound_keep_"), std::string_view("sound_take_")}) {
        if (name.substr(0, prefix.size()) == prefix) {
            const auto rest = name.substr(prefix.size());
            for (const std::uint32_t b : sound_in::keep_bars) {
                if (rest == std::to_string(b)) {
                    return SoundAction{K::keep, static_cast<int>(b)};
                }
            }
        }
    }
    return std::nullopt;
}

std::size_t migrate_take_actions(engine::Mapping& mapping)
{
    std::size_t changed = 0;
    std::vector<engine::Binding> kept;
    kept.reserve(mapping.bindings.size());
    for (auto& b : mapping.bindings) {
        if (b.action.type == engine::ActionType::app) {
            std::string& app = b.action.app;
            if (app == "sound_take_8") {
                ++changed; // no 8 bars tile any more: dropped
                continue;
            }
            const std::string before = app;
            if (app == "sound_stop" || app == "sound_take_4") {
                app = "sound_keep_4";
            } else if (app == "sound_take_1") {
                app = "sound_keep_1";
            } else if (app == "sound_take_2") {
                app = "sound_keep_2";
            } else if (app == "shape_stop_into_b") {
                app = "shape_keep_into_b_4";
            }
            changed += app != before ? 1 : 0;
        }
        kept.push_back(std::move(b));
    }
    mapping.bindings = std::move(kept);
    return changed;
}

// ---------------------------------------------------------------------------
// Debug

std::optional<SoundInDemo> parse_sound_in_demo(std::string_view name)
{
    SoundInDemo d;
    if (name == "listening" || name.empty()) {
    } else if (name == "recording") {
        d.phase = SoundInPhase::recording;
    } else if (name == "nearcap") {
        d.phase = SoundInPhase::recording;
        d.near_cap = true;
    } else if (name == "analyzingrec") {
        d.phase = SoundInPhase::analyzing;
        d.rec_kept = true;
    } else if (name == "armed") {
        d.phase = SoundInPhase::armed;
    } else if (name == "nothing") {
        d.phase = SoundInPhase::nothing_to_keep;
    } else if (name == "lost") {
        d.phase = SoundInPhase::take_lost;
    } else if (name == "loading") {
        d.phase = SoundInPhase::loading;
    } else if (name == "analyzing") {
        d.phase = SoundInPhase::analyzing;
    } else if (name == "loaded") {
        d.phase = SoundInPhase::loaded;
    } else if (name == "failed") {
        d.failed = true;
    } else if (name == "drop") {
        d.drop = true;
    } else if (name == "nosource") {
        d.no_source = true;
    } else {
        return std::nullopt;
    }
    return d;
}

void demo_sound_in_state(ViewState& state, const SoundInDemo& demo, double now_ms)
{
    const std::size_t sel = state.selected < max_tracks ? state.selected : 0;
    TrackView& t = state.tracks[sel];
    state.input_channels = std::max(state.input_channels, 4);
    t.has_sound = demo.phase == SoundInPhase::analyzing || demo.phase == SoundInPhase::loaded;
    t.source = demo.no_source ? engine::TrackSource::none() : engine::TrackSource::stereo(0);
    t.monitor = !demo.no_source;
    t.clip_playing = false;
    t.mute = false;
    if (!demo.no_source) {
        const double beat_ms = 500.0;
        const double swing = 5.0 * std::sin(now_ms / 650.0);
        const double pulse = std::fmod(now_ms, beat_ms) < 110.0 ? 6.0 : 0.0;
        const auto v = static_cast<float>(std::pow(10.0, (-16.0 + swing + pulse) / 20.0));
        t.source_peak = {v, v * 0.82f};
    } else {
        t.source_peak = {};
    }
    t.take_armed = demo.phase == SoundInPhase::armed;
    t.take_bars = 2; // KEEP 2 BARS armed
    // The countdown: beats left to the bar line at 30 BPM.
    t.take_beats_left = 4u - static_cast<std::uint32_t>(std::fmod(now_ms / 2000.0, 4.0));
    // REC (issue #98): running for a few seconds, or near the 30 s cap; the
    // elapsed time moves with the clock.
    t.take_recording = demo.phase == SoundInPhase::recording;
    if (t.take_recording) {
        const double rate = 48000.0;
        const double elapsed = demo.near_cap ? 26.0 + std::fmod(now_ms / 1000.0, 3.5) : 7.4 + std::fmod(now_ms / 1000.0, 12.0);
        state.engine_time = 10'000'000;
        t.take_rec_start = state.engine_time - static_cast<std::int64_t>(elapsed * rate);
        t.take_rec_into = 0;
    }
    t.take_lost = demo.phase == SoundInPhase::take_lost;
    t.key_analyzing = demo.phase == SoundInPhase::analyzing;
    t.root_note = 57; // A2 (C3 = 60)
    t.root_cents = 6.0f;
    t.root_origin = demo.phase == SoundInPhase::loaded ? engine::RootOrigin::detected : engine::RootOrigin::given;
    // A slow tempo, so KEEP 4 BARS is crossed out with its reason (issue #98).
    state.transport.grid_tempo_bpm = 30.0f;
    state.transport.tempo_bpm = 30.0;
    state.transport.song_tempo_bpm = 30.0;
    state.transport.own_tempo_bpm = 30.0;
    TakeLengthView lengths;
    lengths.fits = {true, true, false, false};
    lengths.reasons = {"", "", "4 BARS = 32.00 S > 30.00 S BUFFER", "8 BARS = 64.00 S > 30.00 S BUFFER"};
    lengths.chosen = 4;
    lengths.effective = 2;
    lengths.limit_seconds = 30.0;
    lengths.sample_rate = 48000.0;
    state.take_length = lengths;
}

void demo_sound_in(SoundIn& sound_in, std::size_t track, const SoundInDemo& demo, double now_ms)
{
    LoadInfo info;
    switch (demo.phase) {
    case SoundInPhase::loading:
        info.origin = LoadOrigin::file;
        info.name = "BREAKS_174_FULL.WAV";
        break;
    case SoundInPhase::analyzing:
    case SoundInPhase::loaded:
        if (demo.rec_kept) { // a REC take (issue #98)
            info.origin = LoadOrigin::take;
            info.seconds = 7.42;
            break;
        }
        info.origin = LoadOrigin::file;
        info.name = "BREAKS_174_FULL.WAV";
        info.format = "WAV";
        info.bits = 24;
        info.seconds = 5.52;
        info.converted = true;
        info.file_rate = 44100.0;
        break;
    default: break;
    }
    const std::string error = demo.failed ? "LOAD FAILED: UNSUPPORTED FILE: VOX_TAKE.MP3 (WAV, AIFF OR FLAC ONLY)" : "";
    if (sound_in.track(track).phase != demo.phase || sound_in.track(track).error != error ||
        sound_in.track(track).load.name != info.name) {
        sound_in.force(track, demo.phase, std::move(info), error, now_ms);
    }
}

std::vector<RecentRow> demo_recent_rows(std::int64_t now)
{
    const std::int64_t min = 60 * 1000;
    return {
        {"take-20261124-213304-512-t1", 4.0, "A2", now - 20 * 1000, false},
        {"take-20261124-212051-007-t3", 2.0, "D3", now - 13 * min, false},
        {"take-20261124-190412-880-t1", 8.0, "?", now - 151 * min, false},
        {"take-20261123-231158-301-t2", 1.0, "F#2", now - 22 * 60 * min, false},
        {"take-20261121-002010-044-t5", 4.0, "C3", now - 3 * 24 * 60 * min, true},
        {"take-20261102-174455-919-t1", 2.0, "G#1", now - 22 * 24 * 60 * min, false},
    };
}

} // namespace pun::ui
