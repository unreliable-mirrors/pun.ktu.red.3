// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// EXPORT's file writer (issue #159, ADR 0182, 0008): the rendered mix, and
// the stems if asked, as WAV 16 / 24 / 32-bit float, FLAC 16 / 24 or MP3 320
// (issue #361, ADR 0386), at the source rate or another one.
//
// It takes plain blocks of float stereo (planar or interleaved) at the
// source rate, per output: output 0 is the mix, 1.. the stems in the order
// the settings list them. It knows nothing of the engine's renderer.
//
//   ExportWriter w(settings);
//   if (!w.begin()) ...                    names the files, makes the folders
//   w.write(0, left, right, frames); ...   as the render goes, any output
//   ExportResult r = w.finish();           the last pass, then the renames
//
// Signal path, per output: rate conversion (ExportResampler, when the
// rate differs), then the gain (normalize), then the quantisation: 16-bit
// gets TPDF dither of +-1 LSB (seeded per output: the same export gives the
// same file), 24-bit is rounded, 32-bit float is written as is. Values past
// full scale clip at 16 / 24 bits.
//
// MP3 (LAME, constant 320 kbps, joint stereo): 44.1 or 48 kHz only, so
// export_rate() gives one of them for any rate asked. The encoder gets the
// floats, without dither, clipped at full scale. An ID3v2 tag holds the title
// (the set's name; a stem's track name) and, for a stem, the set as the album;
// the LAME header holds the encoder's delay and padding, so a player that
// reads it plays the render's exact length.
//
// Opus (issue #383, ADR 0409; libopus through libopusenc, an Ogg Opus file):
// VBR at 128, 192 or 256 kbps (ExportFormat::kbps), complexity 10, signal
// MUSIC. Always 48 kHz: any other rate goes through ExportResampler first,
// never libopusenc's resampler. The floats go in without dither, clipped at
// full scale. Vorbis comments hold TITLE, ALBUM (as MP3's tag) and ENCODER;
// the header's pre-skip and the last page's granule position trim the
// encoder's delay and padding, so a decoder plays the render's exact length.
//
// Normalize: the mix's peak (sample peak, measured after the rate
// conversion) goes to -0.3 dBFS (MP3, Opus: -1, as decoding can raise it) over the
// whole export, and every stem gets the same gain, so they still add up (MP3:
// roughly, each file being coded apart). That needs the whole export first:
// the first pass converts the rate and writes 32-bit float temporary files
// (`<file>.f32.tmp`, raw interleaved floats); finish() then applies the gain
// and dither and writes the final files. Without normalize there is one
// pass straight to the final format, with the same result (the same bytes;
// `two_pass` forces the two passes, for tests).
//
// Files: the mix is `<set> <yyyy-mm-dd hhmm>.<ext>` in `folder` (made if
// missing); the stems go in a folder of the same name: `01 <track>.<ext>`
// (the track's number) and `MASTER` (no returns since ADR 0245). Names are
// sanitised for Windows. If the mix's file or the stems folder exists,
// ` 2`, ` 3`... is added to both. Everything is written to `<file>.tmp` and
// renamed when all of it is complete; an existing file is never replaced
// (unless `overwrite`, punk-render's; issue #469).
// Cancel, a failure, or a writer destroyed before finish() removes every
// file it wrote, the stems folder and an `exports` folder it made (if
// empty).
//
// Threads: begin(), write() and finish() on one thread (the export's
// worker); cancel() and progress() from any thread. Not real-time safe.
//
// Failures come back with a short reason in capitals, for the message slot
// (EXPORT FAILED: <reason>).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pun::platform {

enum class ExportType : std::uint8_t { wav, flac, mp3, opus };
enum class ExportDepth : std::uint8_t { int16, int24, float32 }; // FLAC: 16 or 24; MP3 and Opus have none

struct ExportFormat {
    ExportType type = ExportType::wav;
    ExportDepth depth = ExportDepth::int24; // default: WAV 24 (ADR 0182)
    double rate = 0.0;                      // Hz; 0: the source's rate
    int kbps = 0;                           // Opus: 128, 192 or 256 (0: 192)
};

// One stem file.
struct ExportStem {
    enum class Kind : std::uint8_t { track, master }; // the returns went (ADR 0245)
    Kind kind = Kind::track;
    int track = 0;    // tracks: the track's number, from 1
    std::string name; // tracks: the track's name (UTF-8)
};

// When the export was made, local time (the file name's stamp).
struct ExportStamp {
    int year = 2026, month = 1, day = 1, hour = 0, minute = 0;
    [[nodiscard]] static ExportStamp now();
};

struct ExportSettings {
    std::filesystem::path folder; // where the mix goes (default_export_folder)
    std::string set_name;         // UTF-8; empty: UNTITLED
    ExportStamp stamp;
    double source_rate = 48000.0; // the rate of the blocks written
    ExportFormat format;
    bool normalize = false;
    std::vector<ExportStem> stems; // empty: the mix alone
    bool two_pass = false;         // tests: the two passes even without normalize
    // punk-render (issue #469, ADR 0492): the mix's name without its
    // extension (UTF-8, used as given: `-o`); empty: `<set> <yyyy-mm-dd hhmm>`.
    std::string base_name;
    // punk-render's --overwrite: the name is not numbered ` 2`, ` 3`; an
    // existing mix and stem files are replaced (the stems folder kept).
    bool overwrite = false;
    // Called on the worker thread after each block of finish()'s second
    // pass with the progress (0..1); may call cancel(). May be empty.
    std::function<void(float)> on_progress;
};

struct ExportResult {
    bool ok = false;
    std::string reason; // empty when ok
    std::filesystem::path mix;          // the mix's file
    std::filesystem::path stems_folder; // empty without stems
    std::vector<std::filesystem::path> files; // the mix, then the stems in order
    double peak = 0.0;        // the mix's sample peak after rate conversion, before the gain
    double gain = 1.0;        // the gain applied (normalize), linear
    std::int64_t frames = 0;  // the mix's length at the output rate

    explicit operator bool() const noexcept { return ok; }
};

namespace export_reason {
inline constexpr std::string_view cancelled = "CANCELLED";
inline constexpr std::string_view bad_format = "FLAC IS 16 OR 24-BIT";
inline constexpr std::string_view bad_rate = "BAD SAMPLE RATE";
inline constexpr std::string_view bad_bit_rate = "BAD BIT RATE"; // Opus: not 128, 192 or 256
inline constexpr std::string_view cant_make_folder = "CAN'T MAKE THE FOLDER";
inline constexpr std::string_view cant_write = "CAN'T WRITE THE FILE";
inline constexpr std::string_view cant_rename = "CAN'T RENAME THE FILE";
inline constexpr std::string_view file_exists = "THE FILE ALREADY EXISTS";
inline constexpr std::string_view not_started = "NOT STARTED";
} // namespace export_reason

// The target peak of normalize: -0.3 dBFS, -1 dBFS for MP3 and Opus.
inline constexpr double export_normalize_db = -0.3;
inline constexpr double mp3_normalize_db = -1.0;
[[nodiscard]] double export_normalize_target_db(ExportType type) noexcept;

// MP3's one bit rate.
inline constexpr int mp3_kbps = 320;

// Opus: its bit rates, the one used for kbps 0, and its one rate.
inline constexpr int opus_kbps[] = {128, 192, 256};
inline constexpr int opus_default_kbps = 192;
inline constexpr double opus_rate = 48000.0;
// The Opus estimate's overheads: the header packets (OpusHead, OpusTags with
// libopusenc's 512 bytes of padding) and the Ogg pages' headers.
inline constexpr std::uint64_t opus_header_bytes = 800;
inline constexpr double opus_page_bytes_per_second = 80.0;
// The format's Opus bit rate: kbps, or opus_default_kbps when 0.
[[nodiscard]] int export_opus_kbps(const ExportFormat& format) noexcept;

// FLAC's size in the estimate, as a share of the PCM size: a rough figure
// for music (lossless FLAC at level 5 typically gives 50-70%; silence and
// sparse material much less).
inline constexpr double flac_size_ratio = 0.6;
// The header JUCE's WAV writer puts before the audio (RIFF, a JUNK chunk
// kept for an RF64 upgrade, fmt, data).
inline constexpr std::uint64_t wav_header_bytes = 104;

// ".wav", ".flac", ".mp3" or ".opus".
[[nodiscard]] std::string_view export_extension(ExportType type);
[[nodiscard]] int export_bits(ExportDepth depth);
// The output's rate: the format's, or the source's when 0. MP3 goes out at
// 44.1 kHz for 44.1 and its multiples (88.2, 176.4), at 48 for the rest;
// Opus always at 48.
[[nodiscard]] double export_rate(const ExportFormat& format, double source_rate);

// The files' size in bytes: `seconds` of audio at the output rate, the mix
// plus `stems` stem files. WAV is exact (header and samples); FLAC is
// flac_size_ratio of the PCM size; MP3 is exact to within a frame (40,000
// bytes a second, and LAME's header and padding), its small tag left out;
// Opus is the bit rate times the length and the headers (VBR: an estimate,
// real files differ by a few per cent).
[[nodiscard]] std::uint64_t estimate_export_bytes(double seconds, int channels, const ExportFormat& format,
                                                  double source_rate, int stems);

// A name made safe as one Windows file name (UTF-8 in and out): control
// characters and < > : " / \ | ? * become '_', leading spaces and trailing
// dots and spaces go, a reserved device name (CON, PRN, AUX, NUL, COM1-9,
// LPT1-9, with or without an extension) gets a '_', and it is cut to
// `max_bytes` at a character boundary. May come back empty.
[[nodiscard]] std::string sanitize_file_name(std::string_view name, std::size_t max_bytes = 64);
// `<set> <yyyy-mm-dd hhmm>`, the set's name sanitised (UNTITLED if empty).
[[nodiscard]] std::string export_base_name(std::string_view set_name, const ExportStamp& stamp);
// A stem's file name without the extension: `01 KICK`, `MASTER`.
[[nodiscard]] std::string export_stem_name(const ExportStem& stem);

// The default folder (ADR 0182): `exports` beside the set's file, or
// `<documents>\pun.ktu.red.3\exports` for an untitled set (empty path).
[[nodiscard]] std::filesystem::path default_export_folder(const std::filesystem::path& set_path,
                                                          const std::filesystem::path& documents);
// The same; an untitled set's go to app_folders.hpp's exports folder (issue #274).
[[nodiscard]] std::filesystem::path default_export_folder(const std::filesystem::path& set_path);

class ExportWriter {
public:
    explicit ExportWriter(ExportSettings settings);
    ~ExportWriter(); // unfinished: removes what it wrote

    ExportWriter(const ExportWriter&) = delete;
    ExportWriter& operator=(const ExportWriter&) = delete;

    // Picks the names (numbering a clash), makes the folders, opens the
    // temporary files. On failure nothing is left behind.
    ExportResult begin();

    // `frames` frames of output `output` (0: the mix, 1..: the stems), at
    // the source rate. False after a failure or a cancel (finish() then
    // says why).
    bool write(std::size_t output, const float* left, const float* right, std::size_t frames);
    bool write_interleaved(std::size_t output, const float* left_right, std::size_t frames);

    // The end of the input: the rest of the rate conversion, the second
    // pass if any (gain, dither, the final files), then the renames.
    ExportResult finish();

    // Any thread. The worker stops at its next block and cleans up.
    void cancel() noexcept { cancel_.store(true, std::memory_order_relaxed); }
    [[nodiscard]] bool cancelled() const noexcept { return cancel_.load(std::memory_order_relaxed); }
    // Any thread: how far finish() is, 0..1 (its second pass; a one-pass
    // export goes to 1 when its files are closed).
    [[nodiscard]] float progress() const noexcept { return progress_.load(std::memory_order_relaxed); }

    [[nodiscard]] std::size_t outputs() const noexcept { return 1 + settings_.stems.size(); }
    [[nodiscard]] double output_rate() const noexcept { return export_rate(settings_.format, settings_.source_rate); }

    struct Output; // the writer's own

private:
    ExportResult fail(std::string_view reason);
    void clean_up();
    bool consume(Output& o, const float* left, const float* right, std::size_t frames);

    ExportSettings settings_;
    std::vector<std::unique_ptr<Output>> outputs_;
    ExportResult result_;
    std::filesystem::path made_exports_; // the folder made by begin(), if any
    std::filesystem::path made_stems_;   // the stems folder made by begin(), if any
    std::vector<float> scratch_l_, scratch_r_; // write_interleaved's channels
    std::vector<float> raw_block_;             // the first pass's interleaved floats
    std::vector<std::vector<float>> converted_;
    std::atomic<bool> cancel_{false};
    std::atomic<float> progress_{0.0f};
    bool begun_ = false;
    bool failed_ = false;
    bool done_ = false;
};

} // namespace pun::platform
