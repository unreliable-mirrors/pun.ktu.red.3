// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "LayerCache.h"

#include "Theme.h"
#include "UiClock.h"

#include <pun/ui/layer_cache.hpp>

#include <juce_opengl/juce_opengl.h>

#include <algorithm>
#include <mutex>
#include <vector>


namespace pun::app::layer_cache {

namespace {

struct State {
    ui::LayerBudget budget;
    Stats stats;
    bool enabled = true;
    bool software = false; // tests: layers as software images where no OpenGL context is current
    bool installing = false; // a pass-through layer is being set (its setting repaints: no change)
};

State& state()
{
    static State s;
    return s;
}

// The policy's clock: the UI clock (a test's clock in tests). Read on the
// painting thread too, under the message manager's lock.
double now_ms()
{
    return ui_clock::now_ms();
}

// Timing measurements keep the real clock.
double real_ms()
{
    return juce::Time::getMillisecondCounterHiRes();
}

bool shows_children(const juce::Component& c)
{
    for (const auto* k : c.getChildren()) {
        if (k->isVisible() && !k->getBounds().isEmpty()) {
            return true;
        }
    }
    return false;
}

// Pictures of parts destroyed or released where no OpenGL context is current
// (the message thread): kept until the next paint releases them with the
// context current, or the context closes (context_closing). Deleted at JUCE's
// shutdown, before the leak checks; empty by then.
struct Graveyard final : juce::DeletedAtShutdown {
    ~Graveyard() override;
    std::mutex mutex;
    std::vector<juce::Image> images;
};

Graveyard*& graveyard_instance()
{
    static Graveyard* g = nullptr;
    return g;
}

Graveyard::~Graveyard() { graveyard_instance() = nullptr; }

Graveyard* graveyard()
{
    return graveyard_instance();
}

void bury(juce::Image image)
{
    if (image.isNull() || juce::OpenGLImageType::getFrameBufferFrom(image) == nullptr ||
        juce::OpenGLHelpers::isContextActive()) {
        return; // not an OpenGL image, or released right here
    }
    auto* g = graveyard_instance();
    if (g == nullptr) {
        return; // shut down: the context has gone with its textures
    }
    const std::lock_guard lock(g->mutex);
    g->images.push_back(std::move(image));
}

void forward(juce::Component& c, juce::Rectangle<int> area);

// A part's layer. `caching` false: a pass-through one, on a component above
// layered parts: it paints as before and hands its repaints down.
class Layer final : public juce::CachedComponentImage {
public:
    Layer(juce::Component& owner, bool caching) : owner_(owner), caching_(caching) {}
    ~Layer() override { bury(std::move(image_)); }

    void paint(juce::Graphics& g) override;
    bool invalidateAll() override
    {
        mark(owner_.getLocalBounds());
        return true;
    }
    bool invalidate(const juce::Rectangle<int>& area) override
    {
        mark(area);
        return true;
    }
    void releaseResources() override
    {
        bury(std::move(image_));
        image_ = {};
        valid_.clear();
    }

    // Repainted (by itself, or by a component above it in its block).
    void mark(juce::Rectangle<int> area)
    {
        if (state().installing) {
            return;
        }
        if (caching_) {
            policy_.changed(now_ms());
            valid_.subtract(area);
        }
        forward(owner_, area);
    }
    [[nodiscard]] bool current() const
    {
        return caching_ && !image_.isNull() && valid_.containsRectangle(owner_.getLocalBounds());
    }

private:
    void direct(juce::Graphics& g)
    {
        ++state().stats.direct;
        owner_.paintEntireComponent(g, false);
    }
    [[nodiscard]] const juce::ImageType* image_type(juce::Graphics& g) const;
    void hook_parents();
    void make(juce::Rectangle<int> bounds, float scale);

    juce::Component& owner_;
    bool caching_;
    bool parents_hooked_ = false;
    ui::LayerPolicy policy_;
    juce::Image image_;
    juce::RectangleList<int> valid_;
    int image_type_id_ = 0;
};

// Hands a repaint of `area` (c's coordinates) to the layers under it.
void forward(juce::Component& c, juce::Rectangle<int> area)
{
    for (auto* k : c.getChildren()) {
        auto r = area.getIntersection(k->getBounds());
        if (r.isEmpty()) {
            continue;
        }
        r -= k->getPosition();
        if (auto* layer = dynamic_cast<Layer*>(k->getCachedComponentImage())) {
            layer->mark(r);
        } else {
            forward(*k, r);
        }
    }
}

void release_layers(juce::Component& c)
{
    for (auto* k : c.getChildren()) {
        if (auto* layer = dynamic_cast<Layer*>(k->getCachedComponentImage())) {
            layer->releaseResources();
        }
        release_layers(*k);
    }
}

// Deletes the pictures that wait for it.
void empty_graveyard()
{
    std::vector<juce::Image> gone;
    if (auto* g = graveyard()) {
        const std::lock_guard lock(g->mutex);
        gone.swap(g->images);
    }
}

// The pictures are OpenGL images painted by the OpenGL renderer (the same
// pixels as painting in the frame). Painted another way (a snapshot through
// the software renderer, --no-opengl), the part paints directly.
const juce::ImageType* Layer::image_type(juce::Graphics& g) const
{
    static const juce::OpenGLImageType gl_type;
    static const juce::SoftwareImageType software_type;
    const bool software_context = dynamic_cast<juce::LowLevelGraphicsSoftwareRenderer*>(&g.getInternalContext()) != nullptr;
    if (!software_context && juce::OpenGLContext::getCurrentContext() != nullptr) {
        return &gl_type; // the OpenGL renderer's context (its temporary images are OpenGL images)
    }
    if (software_context && state().software) {
        return &software_type;
    }
    return nullptr;
}

// The components above a layered part, up to the frame (or the top-level
// component) or the first with an image cache of another kind, get a
// pass-through layer: their own repaints then reach the part.
void Layer::hook_parents()
{
    parents_hooked_ = true;
    for (auto* p = owner_.getParentComponent(); p != nullptr && p->getParentComponent() != nullptr;
         p = p->getParentComponent()) {
        if (p->getProperties().contains(root_property)) {
            break;
        }
        if (auto* existing = p->getCachedComponentImage()) {
            if (dynamic_cast<Layer*>(existing) == nullptr) {
                break;
            }
            continue;
        }
        auto& st = state();
        st.installing = true;
        p->setCachedComponentImage(new Layer(*p, false));
        st.installing = false;
    }
}

// Paints the out-of-date part of the picture.
void Layer::make(juce::Rectangle<int> bounds, float scale)
{
    const double t0 = real_ms();
    {
        juce::Graphics ig(image_);
        auto& lg = ig.getInternalContext();
        lg.addTransform(juce::AffineTransform::scale(scale));
        for (const auto& r : valid_) {
            lg.excludeClipRectangle(r);
        }
        // On the ground the part is painted on in the frame, the background
        // (the frame and the blocks paint it under their parts): a part that
        // draws translucently on it (a solo-dimmed cell) looks the same, and
        // the picture is opaque.
        lg.setFill(theme::background);
        lg.fillRect(bounds, true);
        lg.setFill(juce::Colours::black);
        owner_.paintEntireComponent(ig, true);
    }
    valid_ = bounds;
    auto& st = state();
    ++st.stats.made;
    st.stats.make_ms += real_ms() - t0;
}

void Layer::paint(juce::Graphics& g)
{
    auto& st = state();
    if (!caching_ || !st.enabled || !owner_.isOpaque() || shows_children(owner_)) {
        if (caching_) {
            direct(g);
        } else {
            owner_.paintEntireComponent(g, false);
        }
        return;
    }
    const auto type = image_type(g);
    if (type == nullptr) {
        direct(g);
        return;
    }
    if (!parents_hooked_) {
        hook_parents();
    }
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const auto bounds = owner_.getLocalBounds();
    const auto image_bounds = bounds * scale;
    if (auto ptr = image_.getPixelData()) {
        // Another kind of image (an OpenGL one in a software paint), or one
        // whose context went away (its contents lost): paint it all again.
        if (image_type_id_ != type->getTypeID()) {
            image_ = {};
            valid_.clear();
        } else if (auto* ext = ptr->getBackupExtensions(); ext != nullptr && ext->needsBackup() && !ext->canBackup()) {
            valid_.clear();
        }
    }
    const bool up_to_date = !image_.isNull() && image_.getBounds() == image_bounds && valid_.containsRectangle(bounds);
    const auto use = policy_.paint(now_ms(), up_to_date);
    if (use == ui::LayerUse::direct || (use == ui::LayerUse::make && !st.budget.take())) {
        direct(g);
        return;
    }
    if (image_.isNull() || image_.getBounds() != image_bounds) {
        image_ = juce::Image(juce::Image::ARGB, std::max(1, image_bounds.getWidth()), std::max(1, image_bounds.getHeight()),
                             true, *type);
        image_.setBackupEnabled(false);
        image_type_id_ = type->getTypeID();
        valid_.clear();
    }
    if (use == ui::LayerUse::make) {
        make(bounds, scale);
    }
    ++st.stats.drawn;
    g.setColour(juce::Colours::black.withAlpha(owner_.getAlpha()));
    g.drawImageTransformed(image_,
                           juce::AffineTransform::scale(static_cast<float>(bounds.getWidth()) / static_cast<float>(image_bounds.getWidth()),
                                                        static_cast<float>(bounds.getHeight()) / static_cast<float>(image_bounds.getHeight())),
                           false);
}

} // namespace

void attach(juce::Component& c)
{
    if (graveyard_instance() == nullptr) {
        graveyard_instance() = new Graveyard(); // here, on the message thread: the painting thread only reads it
    }
    c.setCachedComponentImage(new Layer(c, true));
}

void begin_paint()
{
    state().budget.begin_paint();
    // The pictures of parts that went away, released here with the context
    // current (on the message thread their textures would only leak).
    empty_graveyard();
}

void context_closing(juce::Component& root)
{
    release_layers(root);
    // Last: where the context couldn't be made current, the layers' pictures
    // went there too.
    empty_graveyard();
}

void set_enabled(bool on)
{
    state().enabled = on;
}

bool enabled()
{
    return state().enabled;
}

void use_software_images(bool on)
{
    state().software = on;
}

Stats stats()
{
    return state().stats;
}

bool is_current(const juce::Component& c)
{
    const auto* layer = dynamic_cast<const Layer*>(c.getCachedComponentImage());
    return layer != nullptr && layer->current();
}

bool has_layer(const juce::Component& c)
{
    return dynamic_cast<const Layer*>(c.getCachedComponentImage()) != nullptr;
}

} // namespace pun::app::layer_cache
