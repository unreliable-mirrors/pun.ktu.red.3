// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// --capture-frames (issue #205, ADR 0237): the visuals' frames written to
// files for the website's video. The frames follow the requested rate
// exactly: frame i is the picture at t0 + i / fps, whatever the time a frame
// takes to render and write, so 180 frames at 30 fps are 6 s of animation.
// The frame steps the UI clock to each frame's time (FrameComponent), asks
// for the frame's read-back and writes it here, one frame at a time.
// Message thread only. Not on the audio path.

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>

namespace pun::app {

struct CaptureSpec {
    juce::File folder;  // <folder>/frame-00001.png, ...
    int count = 0;      // frames
    double fps = 30.0;  // frames per second of the visuals' time
};

// The flags' values: the spec, or an error to log. An empty folder: no
// capture asked (no spec, no error).
struct CaptureParse {
    std::optional<CaptureSpec> spec;
    juce::String error;
};
[[nodiscard]] CaptureParse parse_capture(const juce::String& folder, const juce::String& count, const juce::String& fps,
                                         const juce::File& working_directory);

// Frame 1's name is "frame-00001.png" (numbered from 1, five digits or more).
[[nodiscard]] juce::String capture_frame_name(int number);

// The time of the frame at 0-based index: t0 + index * 1000 / fps ms,
// computed from the index (no step added up, so no drift).
[[nodiscard]] double capture_frame_ms(double t0_ms, int index, double fps);

class FrameCapture : private juce::Timer {
public:
    struct Hooks {
        // Show the frame at this time (the clock set, the frame ticked) and
        // ask for its read-back.
        std::function<void(double ms)> show;
        // The read-back once it is in, else nothing yet.
        std::function<std::optional<juce::Image>()> take;
    };
    // done(summary or error, ok) is called last, once; the capture may be
    // destroyed in it.
    FrameCapture(CaptureSpec spec, double t0_ms, Hooks hooks,
                 std::function<void(const juce::String&, bool)> done);
    ~FrameCapture() override;

    // Makes the folder, removes the frame-*.png an earlier capture left
    // there (a longer one's would follow the new frames), then captures.
    void start();
    [[nodiscard]] int written() const noexcept { return written_; }
    [[nodiscard]] bool running() const noexcept { return isTimerRunning(); }

    // A read-back not in after this long is asked for again; after
    // max_asks, the capture fails.
    static constexpr double retry_ms = 2000.0;
    static constexpr int max_asks = 5;

private:
    void timerCallback() override;
    void finish(const juce::String& text, bool ok);

    CaptureSpec spec_;
    double t0_ms_ = 0.0;
    Hooks hooks_;
    std::function<void(const juce::String&, bool)> done_;
    int written_ = 0;
    bool waiting_ = false;
    int asks_ = 0;
    double asked_ms_ = 0.0;
    double started_ms_ = 0.0;
};

} // namespace pun::app
