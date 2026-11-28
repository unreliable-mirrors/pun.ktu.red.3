// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/headless_window.hpp"

namespace pun::test {

namespace {

// A peer with no OS window behind it: bounds as set, always focused (the
// only window the test has, as if in the foreground), every point its own.
class HeadlessPeer final : public juce::ComponentPeer {
public:
    HeadlessPeer(juce::Component& c, int style_flags) : juce::ComponentPeer(c, style_flags) {}

    void* getNativeHandle() const override { return nullptr; }
    void setVisible(bool visible) override { visible_ = visible; }
    void setTitle(const juce::String&) override {}
    void setBounds(const juce::Rectangle<int>& bounds, bool full_screen) override
    {
        bounds_ = bounds;
        full_screen_ = full_screen;
    }
    juce::Rectangle<int> getBounds() const override { return bounds_; }
    juce::Point<float> localToGlobal(juce::Point<float> p) override { return p + bounds_.getPosition().toFloat(); }
    juce::Point<float> globalToLocal(juce::Point<float> p) override { return p - bounds_.getPosition().toFloat(); }
    void setMinimised(bool minimised) override { minimised_ = minimised; }
    bool isMinimised() const override { return minimised_; }
    bool isShowing() const override { return visible_ && !minimised_; }
    void setFullScreen(bool full_screen) override { full_screen_ = full_screen; }
    bool isFullScreen() const override { return full_screen_; }
    void setIcon(const juce::Image&) override {}
    bool contains(juce::Point<int> p, bool) const override { return bounds_.withZeroOrigin().contains(p); }
    juce::ComponentPeer::OptionalBorderSize getFrameSizeIfPresent() const override { return {}; }
    juce::BorderSize<int> getFrameSize() const override { return {}; }
    bool setAlwaysOnTop(bool) override { return true; }
    void toFront(bool) override {}
    void toBehind(juce::ComponentPeer*) override {}
    bool isFocused() const override { return true; }
    void grabFocus() override {}
    void repaint(const juce::Rectangle<int>&) override {}
    void performAnyPendingRepaintsNow() override {}
    void setAlpha(float) override {}
    juce::StringArray getAvailableRenderingEngines() override { return {"Software Renderer"}; }

private:
    void textInputRequired(juce::Point<int>, juce::TextInputTarget&) override {}

    juce::Rectangle<int> bounds_;
    bool visible_ = false;
    bool minimised_ = false;
    bool full_screen_ = false;
};

} // namespace

void HeadlessWindow::show()
{
    addToDesktop(0);
    setVisible(true);
}

juce::ComponentPeer* HeadlessWindow::createNewPeer(int style_flags, void*)
{
    return new HeadlessPeer(*this, style_flags);
}

} // namespace pun::test
