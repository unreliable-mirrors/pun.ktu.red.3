// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// --capture-frames (issue #205, ADR 0237): the flags' parsing, the frames'
// names and times, and a short capture of a few frames through the capture's
// hooks (fake ones here; the app's step the UI clock and read back the GL
// visuals).

#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <FrameCapture.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <optional>
#include <vector>

using pun::app::capture_frame_ms;
using pun::app::capture_frame_name;
using pun::app::CaptureSpec;
using pun::app::FrameCapture;
using pun::app::parse_capture;

namespace {

juce::File temp_folder()
{
    return juce::File(juce::String(pun::test::unique_temp_path("pun-capture").wstring().c_str()));
}

} // namespace

TEST_CASE("capture flags: no folder asks for nothing, a folder needs a frame count, fps defaults to 30")
{
    const juce::File cwd = juce::File::getSpecialLocation(juce::File::tempDirectory);

    const auto none = parse_capture({}, "60", "24", cwd);
    CHECK_FALSE(none.spec.has_value());
    CHECK(none.error.isEmpty());

    const auto plain = parse_capture("frames", "180", {}, cwd);
    REQUIRE(plain.spec.has_value());
    CHECK(plain.error.isEmpty());
    CHECK(plain.spec->folder == cwd.getChildFile("frames"));
    CHECK(plain.spec->count == 180);
    CHECK(plain.spec->fps == 30.0);

#if defined(_WIN32)
    const char* const absolute = "C:\\shots";
#else
    const char* const absolute = "/tmp/shots";
#endif
    const auto ntsc = parse_capture(absolute, "3", "29.97", cwd);
    REQUIRE(ntsc.spec.has_value());
    CHECK(ntsc.spec->folder == juce::File(absolute));
    CHECK(ntsc.spec->fps == Catch::Approx(29.97));
    CHECK(parse_capture("frames", "3", "60", cwd).spec->fps == 60.0);

    for (const char* bad : {"", "0", "-1", "abc", "3.5", "99999999"}) {
        const auto p = parse_capture("frames", bad, {}, cwd);
        CHECK_FALSE(p.spec.has_value());
        CHECK(p.error.startsWith("--capture-count"));
    }
    for (const char* bad : {"0", "-5", "abc", "1.2.3", ".", "5000"}) {
        const auto p = parse_capture("frames", "10", bad, cwd);
        CHECK_FALSE(p.spec.has_value());
        CHECK(p.error.startsWith("--capture-fps"));
    }
}

TEST_CASE("capture frames are named from frame-00001.png and timed from their index, without drift")
{
    CHECK(capture_frame_name(1) == "frame-00001.png");
    CHECK(capture_frame_name(42) == "frame-00042.png");
    CHECK(capture_frame_name(99999) == "frame-99999.png");
    CHECK(capture_frame_name(123456) == "frame-123456.png");

    CHECK(capture_frame_ms(5000.0, 0, 30.0) == 5000.0);
    CHECK(capture_frame_ms(5000.0, 3, 30.0) == 5100.0);
    CHECK(capture_frame_ms(5000.0, 180, 30.0) == 11000.0); // 180 frames at 30 fps: 6 s
    // From the index, not a step added up: frame 9000 at 29.97 fps is 300.3 s in.
    CHECK(capture_frame_ms(0.0, 9000, 29.97) == Catch::Approx(9000.0 * 1000.0 / 29.97).epsilon(1e-15));
}

TEST_CASE("a short capture writes each frame at its time, numbered, and removes an earlier capture's frames")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const auto folder = temp_folder();
    REQUIRE(folder.createDirectory());
    // A longer capture's leftover frame and a file that is not a frame.
    REQUIRE(folder.getChildFile("frame-00009.png").replaceWithText("old"));
    REQUIRE(folder.getChildFile("keep.txt").replaceWithText("mine"));

    CaptureSpec spec;
    spec.folder = folder;
    spec.count = 4;
    spec.fps = 24.0;
    const double t0 = 123456.0;

    std::vector<double> shown;
    std::optional<juce::Image> pending;
    int polls = 0;
    FrameCapture::Hooks hooks;
    hooks.show = [&](double ms) {
        shown.push_back(ms);
        // The frame's picture: its index in the red channel (the read-back of the frame at ms).
        const auto index = static_cast<int>(std::lround((ms - t0) * spec.fps / 1000.0));
        juce::Image image(juce::Image::RGB, 8, 6, true, juce::SoftwareImageType());
        image.clear(image.getBounds(), juce::Colour(static_cast<juce::uint8>(40 * (index + 1)), 10, 20));
        pending = image;
        polls = 0;
    };
    hooks.take = [&]() -> std::optional<juce::Image> {
        if (++polls < 3 || !pending) { // the read-back comes a few polls later
            return std::nullopt;
        }
        auto out = std::move(pending);
        pending.reset();
        return out;
    };
    int done_calls = 0;
    bool done_ok = false;
    juce::String summary;
    FrameCapture capture(spec, t0, hooks, [&](const juce::String& text, bool ok) {
        ++done_calls;
        done_ok = ok;
        summary = text;
    });
    capture.start();
    REQUIRE(pun::test::pump_messages_until([&] { return done_calls > 0; }, std::chrono::seconds(20)));
    // A pump after the end: nothing more is shown or written.
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(50));

    CHECK(done_calls == 1);
    CHECK(done_ok);
    CHECK(summary.startsWith("captured 4 frames (8x6) at 24.000 fps, 0.167 s of the visuals"));
    CHECK(capture.written() == 4);
    CHECK_FALSE(capture.running());
    REQUIRE(shown.size() == 4); // one show per frame: each read-back came within the retry time
    for (std::size_t i = 0; i < shown.size(); ++i) {
        CHECK(shown[i] == capture_frame_ms(t0, static_cast<int>(i), 24.0));
    }
    CHECK(shown[1] - shown[0] == Catch::Approx(1000.0 / 24.0));

    const auto frames = folder.findChildFiles(juce::File::findFiles, false, "frame-*.png");
    CHECK(frames.size() == 4);
    CHECK_FALSE(folder.getChildFile("frame-00009.png").exists());
    CHECK(folder.getChildFile("keep.txt").loadFileAsString() == "mine");
    for (int n = 1; n <= 4; ++n) {
        const auto file = folder.getChildFile(capture_frame_name(n));
        REQUIRE(file.existsAsFile());
        const auto image = juce::ImageFileFormat::loadFrom(file);
        REQUIRE(image.isValid());
        CHECK(image.getWidth() == 8);
        CHECK(image.getHeight() == 6);
        CHECK(static_cast<int>(image.getPixelAt(3, 3).getRed()) == 40 * n);
    }
    (void)folder.deleteRecursively();
}
