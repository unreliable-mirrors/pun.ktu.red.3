// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FrameCapture.h"

#include <utility>

namespace pun::app {

namespace {

double real_ms()
{
    return juce::Time::getMillisecondCounterHiRes();
}

constexpr int max_frames = 1000000;
constexpr double max_fps = 1000.0;

} // namespace

CaptureParse parse_capture(const juce::String& folder, const juce::String& count, const juce::String& fps,
                           const juce::File& working_directory)
{
    CaptureParse out;
    const auto dir = folder.trim();
    if (dir.isEmpty()) {
        return out;
    }
    const auto n = count.trim();
    if (n.isEmpty() || !n.containsOnly("0123456789") || n.length() > 7 || n.getIntValue() < 1 ||
        n.getIntValue() > max_frames) {
        out.error = "--capture-count: give the number of frames, 1 to " + juce::String(max_frames) + " (got \"" +
                    count + "\")";
        return out;
    }
    CaptureSpec spec;
    spec.folder = working_directory.getChildFile(dir);
    spec.count = n.getIntValue();
    if (const auto f = fps.trim(); f.isNotEmpty()) {
        const bool number = f.containsOnly("0123456789.") && f.indexOfChar('.') == f.lastIndexOfChar('.') &&
                            f.containsAnyOf("0123456789");
        const double value = number ? f.getDoubleValue() : 0.0;
        if (!(value > 0.0 && value <= max_fps)) {
            out.error = "--capture-fps: give frames per second, above 0 and up to " + juce::String(max_fps, 0) +
                        " (got \"" + fps + "\")";
            return out;
        }
        spec.fps = value;
    }
    out.spec = spec;
    return out;
}

juce::String capture_frame_name(int number)
{
    return "frame-" + juce::String(number).paddedLeft('0', 5) + ".png";
}

double capture_frame_ms(double t0_ms, int index, double fps)
{
    return t0_ms + static_cast<double>(index) * 1000.0 / fps;
}

FrameCapture::FrameCapture(CaptureSpec spec, double t0_ms, Hooks hooks,
                           std::function<void(const juce::String&, bool)> done)
    : spec_(std::move(spec)), t0_ms_(t0_ms), hooks_(std::move(hooks)), done_(std::move(done))
{
}

FrameCapture::~FrameCapture()
{
    stopTimer();
}

void FrameCapture::start()
{
    if (!spec_.folder.createDirectory()) {
        finish("could not make the capture folder " + spec_.folder.getFullPathName(), false);
        return;
    }
    for (const auto& old : spec_.folder.findChildFiles(juce::File::findFiles, false, "frame-*.png")) {
        (void)old.deleteFile();
    }
    started_ms_ = real_ms();
    startTimer(1);
}

void FrameCapture::timerCallback()
{
    if (!waiting_) {
        waiting_ = true;
        asks_ = 1;
        asked_ms_ = real_ms();
        hooks_.show(capture_frame_ms(t0_ms_, written_, spec_.fps));
        return;
    }
    auto image = hooks_.take();
    if (!image) {
        if (real_ms() - asked_ms_ < retry_ms) {
            return;
        }
        if (asks_ >= max_asks) {
            finish("capture: frame " + juce::String(written_ + 1) + " was not read back (" + juce::String(asks_) +
                       " asks); " + juce::String(written_) + " frames written to " + spec_.folder.getFullPathName(),
                   false);
            return;
        }
        ++asks_;
        asked_ms_ = real_ms();
        hooks_.show(capture_frame_ms(t0_ms_, written_, spec_.fps)); // the same time again
        return;
    }
    const auto file = spec_.folder.getChildFile(capture_frame_name(written_ + 1));
    bool ok = false;
    {
        juce::FileOutputStream out(file);
        juce::PNGImageFormat png;
        ok = out.openedOk() && png.writeImageToStream(*image, out);
    }
    if (!ok) {
        finish("capture: could not write " + file.getFullPathName(), false);
        return;
    }
    ++written_;
    waiting_ = false;
    if (written_ >= spec_.count) {
        juce::String s;
        s << "captured " << written_ << " frames (" << image->getWidth() << "x" << image->getHeight() << ") at "
          << juce::String(spec_.fps, 3) << " fps, " << juce::String(written_ / spec_.fps, 3)
          << " s of the visuals, to " << spec_.folder.getFullPathName() << " in "
          << juce::String((real_ms() - started_ms_) / 1000.0, 1) << " s";
        finish(s, true);
    }
}

void FrameCapture::finish(const juce::String& text, bool ok)
{
    stopTimer();
    if (auto done = std::move(done_)) {
        done(text, ok); // last: it may destroy this
    }
}

} // namespace pun::app
