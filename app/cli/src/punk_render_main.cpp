// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// punk-render (issue #469, ADR 0492): renders a .punk3 set to audio files
// from the command line, as the app's EXPORT does. No window, no audio
// device: the set is read with platform::SetFile, rendered by EXPORT's job
// (app/export, export_job_spec: the same spec as the EXPORT panel's) and
// written by the export writer. See render_args.hpp for the options.
//
// stdout: each file written, its full path, one per line (the mix first).
// stderr: progress (unless --quiet), warnings and errors.
// Ctrl+C cancels: the job stops, the writer removes what it wrote (it
// writes .tmp files and renames them only when complete); exit 130.

#include "ExportJob.h"

#include <pun/cli/render_args.hpp>
#include <pun/platform/export_writer.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/set_session.hpp>

#include <juce_core/juce_core.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef PUN_VERSION
#define PUN_VERSION "0.0.0"
#endif

namespace {

namespace fs = std::filesystem;
using namespace pun;

static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> interrupted{false};

extern "C" void on_interrupt(int)
{
    interrupted.store(true, std::memory_order_relaxed);
}

bool stderr_is_terminal()
{
#ifdef _WIN32
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(fileno(stderr)) != 0;
#endif
}

void error_line(const std::string& s)
{
    std::fprintf(stderr, "punk-render: %s\n", s.c_str());
    std::fflush(stderr);
}

std::string minutes_seconds(double seconds)
{
    const auto s = static_cast<long long>(seconds + 0.5);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld:%02lld", s / 60, s % 60);
    return buf;
}

// The progress on stderr: on a terminal one line, rewritten; otherwise a
// line per PREPARING count and per 10%.
class Progress {
public:
    explicit Progress(bool quiet) : quiet_(quiet), terminal_(stderr_is_terminal()) {}

    void show(const ui::ExportRunProgress& p)
    {
        if (quiet_) {
            return;
        }
        std::string text = cli::progress_text(p);
        if (text.empty()) {
            return;
        }
        if (!terminal_ && p.phase != ui::ExportJobPhase::preparing) {
            const int tens = ui::export_percent(p) / 10 * 10;
            text = std::to_string(tens) + "%";
        }
        if (text == last_) {
            return;
        }
        last_ = text;
        if (terminal_) {
            std::fprintf(stderr, "\r%-24s", text.c_str());
            open_ = true;
        } else {
            std::fprintf(stderr, "%s\n", text.c_str());
        }
        std::fflush(stderr);
    }

    void end()
    {
        if (open_) {
            std::fprintf(stderr, "\n");
            std::fflush(stderr);
            open_ = false;
        }
    }

private:
    bool quiet_;
    bool terminal_;
    bool open_ = false;
    std::string last_;
};

int run(const std::vector<std::string>& arguments)
{
    const cli::ParseResult parsed = cli::parse_render_args(arguments);
    if (!parsed.ok()) {
        error_line(parsed.error);
        std::fprintf(stderr, "(punk-render --help for the options)\n");
        return cli::exit_usage;
    }
    const cli::RenderArgs& args = parsed.args;
    if (args.help) {
        std::fputs(cli::usage_text().c_str(), stdout);
        return cli::exit_done;
    }
    if (args.version) {
        std::printf("%s\n", cli::version_text(PUN_VERSION).c_str());
        return cli::exit_done;
    }

    // The set.
    std::error_code ec;
    const fs::path set_path = fs::absolute(cli::utf8_path(args.sets.front()), ec);
    const std::string set_text = args.sets.front();
    if (ec || !fs::is_regular_file(set_path, ec)) {
        error_line("can't read " + set_text + ": " + std::string(platform::set_reason::not_found));
        return cli::exit_usage;
    }
    platform::SetReadResult read = platform::SetFile::read(set_path);
    if (!read) {
        error_line("can't read " + set_text + ": " + read.reason);
        return cli::exit_usage;
    }
    engine::SetState set = std::move(*read.state);

    // --mute / --solo over the set's own (the file isn't changed).
    if (const std::string error = cli::apply_mute_solo(args, set); !error.empty()) {
        error_line(set_text + ": " + error);
        return cli::exit_usage;
    }

    // The range and the files.
    const cli::ResolvedRange range = cli::resolve_range(args, set);
    if (!range.ok()) {
        error_line(set_text + ": " + range.error);
        return cli::exit_usage;
    }
    const platform::ExportFormat format = app::export_format(args.choices);
    const cli::OutputTarget target = cli::output_target(
        args, platform::default_export_folder(set_path, fs::path{}), platform::export_extension(format.type));
    if (!target.ok()) {
        error_line(target.error);
        return cli::exit_usage;
    }

    // --bpm: the set at another tempo (the file is not changed).
    std::string set_name = ui::set_display_name(set_path);
    std::vector<std::string> warnings;
    if (args.bpm) {
        warnings = cli::apply_tempo(set, *args.bpm);
        set_name += " " + cli::tempo_text(*args.bpm) + " BPM";
    }

    // Warnings: the render goes on.
    for (const auto& w : cli::speech_warnings(set)) {
        warnings.push_back(w);
    }
    for (const auto& w : warnings) {
        error_line("warning: " + w);
    }
    const std::string rate_note = ui::export_rate_note(args.choices, cli::set_rate_hz,
                                                       platform::export_rate(format, cli::set_rate_hz));
    if (!rate_note.empty()) {
        error_line("note: " + rate_note);
    }

    app::ExportJobSpec spec = app::export_job_spec(
        std::move(set), args.choices, range.effective, range.step, range.scene, range.bars, cli::set_rate_hz,
        fs::absolute(target.folder, ec), std::move(set_name), platform::ExportStamp::now());
    spec.write.base_name = target.base_name;
    spec.write.overwrite = args.overwrite;

    std::signal(SIGINT, on_interrupt);
    std::signal(SIGTERM, on_interrupt);

    app::ExportJob job(std::move(spec));
    Progress progress(args.quiet);
    job.start();
    bool cancel_sent = false;
    while (!job.finished()) {
        if (!cancel_sent && interrupted.load(std::memory_order_relaxed)) {
            job.cancel();
            cancel_sent = true;
        }
        progress.show(job.progress());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    progress.show(job.progress());
    progress.end();

    const app::ExportOutcome& o = job.outcome();
    switch (o.status) {
    case app::ExportOutcome::Status::done: {
        for (const auto& f : o.files) {
            std::printf("%s\n", cli::path_utf8(fs::absolute(f, ec)).c_str());
        }
        std::fflush(stdout);
        if (!args.quiet) {
            std::string done = "done: " + cli::path_utf8(o.mix.filename()) + " (" + minutes_seconds(o.seconds) + ")";
            if (o.silent > 0) {
                done += ", " + std::to_string(o.silent) + " silent " + (o.silent == 1 ? "stem" : "stems") +
                        " left out";
            }
            std::fprintf(stderr, "%s\n", done.c_str());
        }
        return cli::exit_done;
    }
    case app::ExportOutcome::Status::cancelled:
        error_line("cancelled: nothing written");
        return interrupted.load() ? cli::exit_cancelled : cli::exit_failed;
    case app::ExportOutcome::Status::failed: break;
    }
    error_line(ui::export_failed_text(o.reason));
    return cli::exit_failed;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8); // the paths printed are UTF-8
    std::vector<std::string> arguments;
    for (int i = 1; i < argc; ++i) {
        arguments.push_back(juce::String(argv[i]).toStdString());
    }
    return run(arguments);
}
#else
int main(int argc, char** argv)
{
    std::vector<std::string> arguments;
    for (int i = 1; i < argc; ++i) {
        arguments.emplace_back(argv[i]);
    }
    return run(arguments);
}
#endif
