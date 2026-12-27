// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "ExportJob.h"

#include <pun/ui/view_state.hpp>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cctype>
#include <system_error>

namespace pun::app {

namespace {

std::string upper(std::string s)
{
    for (auto& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

} // namespace

platform::ExportFormat export_format(const ui::ExportChoices& c)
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

ExportJobSpec export_job_spec(engine::SetState set, const ui::ExportChoices& choices, ui::ExportRangeChoice effective,
                              std::optional<std::size_t> selected, engine::SceneId scene, std::uint32_t scene_bars,
                              double set_rate, std::filesystem::path folder, std::string set_name,
                              const platform::ExportStamp& stamp)
{
    ExportJobSpec spec;
    spec.set = std::move(set);
    spec.render = ui::export_render_settings(choices, effective, selected, scene, scene_bars, set_rate);
    spec.write.folder = std::move(folder);
    spec.write.set_name = std::move(set_name);
    spec.write.stamp = stamp;
    spec.write.source_rate = spec.render.sample_rate;
    spec.write.format = export_format(choices);
    spec.write.normalize = choices.normalize;
    spec.track_names =
        ui::export_track_names(spec.set.row, std::max<std::size_t>(ui::max_tracks, spec.set.tracks.size()));
    return spec;
}

// The render's blocks into the writer: output 0 the mix, then each track,
// then MASTER (the writer's stems, listed in begin(); no returns since
// ADR 0245)
class ExportJob::Sink final : public engine::ExportSink {
public:
    Sink(ExportJob& job, platform::ExportSettings settings, std::vector<ui::ExportTrackName> names)
        : job_(job), settings_(std::move(settings)), names_(std::move(names))
    {
    }

    bool begin(const engine::ExportStart& s) override
    {
        settings_.source_rate = s.sample_rate;
        settings_.stems.clear();
        tracks_ = s.tracks;
        if (tracks_ > 0) {
            for (std::size_t t = 0; t < tracks_; ++t) {
                platform::ExportStem stem;
                stem.kind = platform::ExportStem::Kind::track;
                stem.track = t < names_.size() ? names_[t].number : static_cast<int>(t + 1);
                stem.name = t < names_.size() ? names_[t].name : "TRACK " + std::to_string(t + 1);
                settings_.stems.push_back(std::move(stem));
            }
            settings_.stems.push_back({platform::ExportStem::Kind::master, 0, {}});
        }
        settings_.on_progress = [this](float f) {
            job_.write_fraction_.store(f, std::memory_order_relaxed);
            if (job_.cancel_.load(std::memory_order_relaxed) && writer_ != nullptr) {
                writer_->cancel();
            }
        };
        writer_ = std::make_unique<platform::ExportWriter>(settings_);
        const auto r = writer_->begin();
        if (!r) {
            reason_ = r.reason;
            return false;
        }
        return true;
    }

    bool write(const engine::ExportBlock& b) override
    {
        auto& w = *writer_;
        const auto put = [&](std::size_t output, const engine::ExportStereo& s) {
            if (s.left == nullptr || s.right == nullptr) {
                zeros_.assign(b.frames, 0.0f);
                return w.write(output, zeros_.data(), zeros_.data(), b.frames);
            }
            return w.write(output, s.left, s.right, b.frames);
        };
        if (!put(0, b.master)) {
            return false;
        }
        if (settings_.stems.empty()) {
            return true;
        }
        std::size_t out = 1;
        for (std::size_t t = 0; t < tracks_; ++t) {
            if (!put(out++, t < b.tracks.size() ? b.tracks[t] : engine::ExportStereo{})) {
                return false;
            }
        }
        return put(out, b.master); // MASTER
    }

    [[nodiscard]] platform::ExportWriter* writer() noexcept { return writer_.get(); }
    [[nodiscard]] const std::string& reason() const noexcept { return reason_; }
    [[nodiscard]] std::size_t tracks() const noexcept { return tracks_; }
    void close()
    {
        writer_.reset(); // unfinished: it removes what it wrote
    }

private:
    ExportJob& job_;
    platform::ExportSettings settings_;
    std::vector<ui::ExportTrackName> names_;
    std::unique_ptr<platform::ExportWriter> writer_;
    std::size_t tracks_ = 0;
    std::string reason_;
    std::vector<float> zeros_;
};

class ExportJob::Worker final : public juce::Thread {
public:
    explicit Worker(ExportJob& job) : juce::Thread("pun export"), job_(job) {}
    void run() override
    {
        job_.outcome_ = job_.run_here();
        job_.finished_.store(true, std::memory_order_release);
    }

private:
    ExportJob& job_;
};

std::vector<bool> export_own_tracks(const engine::SetState& set)
{
    std::vector<bool> own;
    const auto mark = [&](std::size_t t) {
        if (t >= own.size()) {
            own.resize(t + 1, false);
        }
        own[t] = true;
    };
    if (set.row.present) {
        for (const auto& r : set.row.tracks) {
            mark(r.track);
        }
        return own;
    }
    const std::size_t n = std::max<std::size_t>({1, set.tracks.size(), set.channels.size()});
    for (std::size_t t = 0; t < n; ++t) {
        mark(t);
    }
    return own;
}

ExportJob::ExportJob(ExportJobSpec spec)
    : spec_(std::move(spec)), render_(spec_.set, spec_.render), own_tracks_(export_own_tracks(spec_.set))
{
    spec_.set = {}; // the render keeps its own copy
}

ExportJob::~ExportJob()
{
    cancel();
    if (worker_ != nullptr) {
        worker_->stopThread(30000);
    }
}

void ExportJob::start()
{
    if (started_) {
        return;
    }
    started_ = true;
    worker_ = std::make_unique<Worker>(*this);
    // Below the audio thread (which the device runs at its own, higher
    // priority): the live audio comes first.
    worker_->startThread(juce::Thread::Priority::low);
}

void ExportJob::cancel() noexcept
{
    cancel_.store(true, std::memory_order_relaxed);
    render_.cancel();
}

ui::ExportRunProgress ExportJob::progress() const noexcept
{
    ui::ExportRunProgress p;
    p.two_pass = spec_.write.normalize || spec_.write.two_pass;
    const auto r = render_.progress();
    p.prepare_done = r.prepare_done;
    p.prepare_total = r.prepare_total;
    p.frames_done = r.frames_done;
    p.frames_total = r.frames_total;
    p.write_fraction = write_fraction_.load(std::memory_order_relaxed);
    if (finished()) {
        p.phase = ui::ExportJobPhase::finished;
    } else if (writing_.load(std::memory_order_relaxed)) {
        p.phase = ui::ExportJobPhase::writing;
    } else if (r.phase == engine::ExportPhase::rendering || r.phase == engine::ExportPhase::finished) {
        p.phase = ui::ExportJobPhase::rendering;
    } else if (started_) {
        p.phase = ui::ExportJobPhase::preparing;
    }
    return p;
}

ExportOutcome ExportJob::run_here()
{
    ExportOutcome o;
    Sink sink(*this, spec_.write, spec_.track_names);
    const engine::ExportResult rendered = render_.run(sink);
    if (rendered.status == engine::ExportStatus::cancelled || cancel_.load(std::memory_order_relaxed)) {
        sink.close();
        o.status = ExportOutcome::Status::cancelled;
        o.reason = std::string(platform::export_reason::cancelled);
        return o;
    }
    if (rendered.status == engine::ExportStatus::failed) {
        // The writer's reason when it refused (it says why on finish()).
        std::string reason = sink.reason();
        if (reason.empty() && sink.writer() != nullptr) {
            const auto w = sink.writer()->finish();
            reason = w.reason;
        }
        sink.close();
        o.status = ExportOutcome::Status::failed;
        o.reason = reason.empty() ? upper(rendered.error) : reason;
        return o;
    }
    writing_.store(true, std::memory_order_relaxed);
    platform::ExportResult written = sink.writer()->finish();
    if (!written) {
        const bool cancelled = written.reason == platform::export_reason::cancelled;
        sink.close();
        o.status = cancelled ? ExportOutcome::Status::cancelled : ExportOutcome::Status::failed;
        o.reason = written.reason;
        return o;
    }
    sink.close(); // finished: nothing to remove
    // The silent tracks' stems go (ADR 0182: silent tracks are left out).
    // The files are the mix, then the stems in order: track t is file 1 + t.
    // Issue #477: the engine's empty slots are written and removed too, but
    // only the set's own tracks (the row's) count as left out.
    o.files.push_back(written.files.empty() ? written.mix : written.files.front());
    for (std::size_t i = 1; i < written.files.size(); ++i) {
        const std::size_t t = i - 1;
        if (t < sink.tracks() && t < rendered.track_peaks.size() && !(rendered.track_peaks[t] > 0.0f)) {
            std::error_code ec;
            std::filesystem::remove(written.files[i], ec);
            if (t < own_tracks_.size() && own_tracks_[t]) {
                ++o.silent;
            }
            continue;
        }
        o.files.push_back(written.files[i]);
    }
    o.status = ExportOutcome::Status::done;
    o.mix = written.mix;
    o.stems_folder = written.stems_folder;
    const double rate = platform::export_rate(spec_.write.format, spec_.render.sample_rate);
    o.seconds = rate > 0.0 ? static_cast<double>(written.frames) / rate : 0.0;
    return o;
}

} // namespace pun::app
