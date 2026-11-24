#include "TextCache.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <atomic>
#include <mutex>
#include <unordered_map>

namespace pun::app::text_cache {

namespace {

enum class Kind : std::uint8_t { text, fitted, line };

struct Key {
    juce::String s;
    juce::Font font{juce::FontOptions{}};
    Kind kind = Kind::text;
    bool ellipses = false;
    std::uint8_t scale = 1;
    std::uint8_t fx = 0; // the origin's sub-pixel offset, in 1/256 px
    std::uint8_t fy = 0;
    int w = 0; // the box, in 1/256 px (text) or whole px (fitted)
    int h = 0;
    int just = 0;
    int lines = 0;
    float min_scale = 0.0f;
    juce::uint32 argb = 0;

    bool operator==(const Key& o) const
    {
        return kind == o.kind && ellipses == o.ellipses && scale == o.scale && fx == o.fx && fy == o.fy && w == o.w &&
               h == o.h && just == o.just && lines == o.lines && min_scale == o.min_scale && argb == o.argb && s == o.s &&
               font == o.font;
    }
};

struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept
    {
        std::size_t h = static_cast<std::size_t>(k.s.hash());
        auto mix = [&h](std::size_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); };
        mix(static_cast<std::size_t>(k.font.getTypefaceName().hash()));
        mix(std::hash<float>{}(k.font.getHeight()));
        mix(static_cast<std::size_t>(k.kind) | (static_cast<std::size_t>(k.fx) << 8) | (static_cast<std::size_t>(k.fy) << 16) |
            (static_cast<std::size_t>(k.scale) << 24));
        mix(static_cast<std::size_t>(k.w) * 31u + static_cast<std::size_t>(k.h));
        mix(static_cast<std::size_t>(k.just) * 7u + static_cast<std::size_t>(k.lines));
        mix(k.argb);
        return h;
    }
};

// width()'s key (issue #96).
struct WidthKey {
    juce::String s;
    juce::Font font{juce::FontOptions{}};
    bool operator==(const WidthKey& o) const { return s == o.s && font == o.font; }
};

struct WidthKeyHash {
    std::size_t operator()(const WidthKey& k) const noexcept
    {
        std::size_t h = static_cast<std::size_t>(k.s.hash());
        h ^= static_cast<std::size_t>(k.font.getTypefaceName().hash()) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= std::hash<float>{}(k.font.getHeight()) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return h;
    }
};

struct Entry {
    juce::Image image;          // null when the text has no glyphs
    juce::Point<int> offset;    // the image's top-left from the origin's whole pixel
    std::uint64_t last_use = 0; // the draw count when it was last drawn
};

constexpr std::size_t keep_entries = 1536; // past this, entries not drawn lately go
constexpr std::uint64_t recent_draws = 2048;

struct Cache final : juce::DeletedAtShutdown {
    ~Cache() override;
    std::mutex mutex;
    std::unordered_map<Key, Entry, KeyHash> map;
    std::unordered_map<WidthKey, float, WidthKeyHash> widths; // width(): (text, font) -> px (issue #96)
    std::uint64_t draws = 0;
    std::uint64_t made = 0;
    std::size_t purge_at = keep_entries;
    std::atomic<bool> enabled{true};
};

Cache*& instance()
{
    static Cache* c = nullptr;
    return c;
}

Cache::~Cache() { instance() = nullptr; }

// Deleted at JUCE's shutdown, so its images go before the leak check.
Cache& cache()
{
    auto*& c = instance();
    if (c == nullptr) {
        c = new Cache();
    }
    return *c;
}

juce::GlyphArrangement arrange(const Key& k, float w, float h)
{
    juce::GlyphArrangement a;
    switch (k.kind) {
    case Kind::text: // as Graphics::drawText
        a.addCurtailedLineOfText(k.font, k.s, 0.0f, 0.0f, w, k.ellipses);
        a.justifyGlyphs(0, a.getNumGlyphs(), 0.0f, 0.0f, w, h, juce::Justification(k.just));
        break;
    case Kind::fitted: // as Graphics::drawFittedText
        a.addFittedText(k.font, k.s, 0.0f, 0.0f, w, h, juce::Justification(k.just), k.lines, k.min_scale);
        break;
    case Kind::line: // as GlyphArrangement::addLineOfText
        a.addLineOfText(k.font, k.s, 0.0f, 0.0f);
        break;
    }
    return a;
}

Entry make(const Key& k, float w, float h, juce::Colour colour)
{
    Entry e;
    const auto a = arrange(k, w, h);
    if (a.getNumGlyphs() == 0) {
        return e;
    }
    const float fx = static_cast<float>(k.fx) / 256.0f;
    const float fy = static_cast<float>(k.fy) / 256.0f;
    // The glyph boxes, widened for ink past them.
    const auto box = a.getBoundingBox(0, -1, true).translated(fx, fy);
    const int margin = 2 + static_cast<int>(std::ceil(k.font.getHeight() * 0.25f));
    const auto pixels = box.getSmallestIntegerContainer().expanded(margin);
    if (pixels.isEmpty()) {
        return e;
    }
    const int s = k.scale;
    e.offset = pixels.getPosition();
    e.image = juce::Image(juce::Image::ARGB, pixels.getWidth() * s, pixels.getHeight() * s, true, juce::SoftwareImageType());
    juce::Graphics ig(e.image);
    if (s != 1) {
        ig.addTransform(juce::AffineTransform::scale(static_cast<float>(s)));
    }
    ig.setColour(colour);
    a.draw(ig, juce::AffineTransform::translation(fx - static_cast<float>(pixels.getX()), fy - static_cast<float>(pixels.getY())));
    return e;
}

std::uint8_t sub_pixel(float v, int& whole)
{
    const float f = std::floor(v);
    whole = static_cast<int>(f);
    return static_cast<std::uint8_t>(std::min(255, static_cast<int>((v - f) * 256.0f)));
}

// Draws the cached image of `k` with its origin at `origin`. False when it
// cannot (switched off, or a display scale other than 1 or 2): draw directly
// then.
bool draw_cached(juce::Graphics& g, Key&& k, juce::Point<float> origin, float w, float h, juce::Colour colour)
{
    if (!cache().enabled.load(std::memory_order_relaxed)) {
        return false;
    }
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    if (std::abs(scale - 1.0f) < 1.0e-4f) {
        k.scale = 1;
    } else if (std::abs(scale - 2.0f) < 1.0e-4f) {
        k.scale = 2;
    } else {
        return false;
    }
    const int image_scale = k.scale;
    int ix = 0;
    int iy = 0;
    k.fx = sub_pixel(origin.x, ix);
    k.fy = sub_pixel(origin.y, iy);
    k.argb = colour.getARGB();

    auto& c = cache();
    juce::Image image;
    juce::Point<int> offset;
    {
        const std::lock_guard lock(c.mutex);
        ++c.draws;
        auto it = c.map.find(k);
        if (it == c.map.end()) {
            if (c.map.size() >= c.purge_at) {
                for (auto i = c.map.begin(); i != c.map.end();) {
                    i = i->second.last_use + recent_draws < c.draws ? c.map.erase(i) : std::next(i);
                }
                c.purge_at = std::max(keep_entries, c.map.size() + keep_entries / 2);
            }
            auto e = make(k, w, h, colour);
            ++c.made;
            it = c.map.emplace(std::move(k), std::move(e)).first;
        }
        it->second.last_use = c.draws;
        image = it->second.image;
        offset = it->second.offset;
    }
    // The colour's alpha is in the image: draw it opaque (an image is drawn
    // at the current colour's opacity), then leave g in the text's colour,
    // as drawing it directly after setColour would.
    g.setColour(colour.withAlpha(1.0f));
    if (!image.isNull()) {
        const auto at = juce::Point<int>(ix, iy) + offset;
        if (image_scale == 1) {
            g.drawImageAt(image, at.x, at.y);
        } else {
            g.drawImageTransformed(image, juce::AffineTransform::scale(1.0f / static_cast<float>(image_scale))
                                              .translated(static_cast<float>(at.x), static_cast<float>(at.y)));
        }
    }
    g.setColour(colour);
    return true;
}

} // namespace

void draw(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> area, juce::Justification just,
          bool use_ellipses, juce::Colour colour)
{
    if (s.isEmpty() || !g.clipRegionIntersects(area.getSmallestIntegerContainer())) {
        return;
    }
    Key k;
    k.s = s;
    k.font = g.getCurrentFont();
    k.kind = Kind::text;
    k.ellipses = use_ellipses;
    k.w = juce::roundToInt(area.getWidth() * 256.0f);
    k.h = juce::roundToInt(area.getHeight() * 256.0f);
    k.just = just.getFlags();
    if (!draw_cached(g, std::move(k), area.getPosition(), area.getWidth(), area.getHeight(), colour)) {
        g.setColour(colour);
        g.drawText(s, area, just, use_ellipses);
    }
}

void draw(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> area, juce::Justification just,
          bool use_ellipses, juce::Colour colour)
{
    draw(g, s, area.toFloat(), just, use_ellipses, colour);
}

void draw_fitted(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> area, juce::Justification just,
                 int max_lines, float min_horizontal_scale, juce::Colour colour)
{
    if (s.isEmpty() || area.isEmpty() || !g.clipRegionIntersects(area)) {
        return;
    }
    Key k;
    k.s = s;
    k.font = g.getCurrentFont();
    k.kind = Kind::fitted;
    k.w = area.getWidth();
    k.h = area.getHeight();
    k.just = just.getFlags();
    k.lines = max_lines;
    k.min_scale = min_horizontal_scale;
    if (!draw_cached(g, std::move(k), area.getPosition().toFloat(), static_cast<float>(area.getWidth()),
                     static_cast<float>(area.getHeight()), colour)) {
        g.setColour(colour);
        g.drawFittedText(s, area, just, max_lines, min_horizontal_scale);
    }
}

void draw_line(juce::Graphics& g, const juce::String& s, const juce::Font& font, juce::Point<float> baseline,
               juce::Colour colour)
{
    if (s.isEmpty()) {
        return;
    }
    Key k;
    k.s = s;
    k.font = font;
    k.kind = Kind::line;
    if (!draw_cached(g, std::move(k), baseline, 0.0f, 0.0f, colour)) {
        juce::GlyphArrangement a;
        a.addLineOfText(font, s, 0.0f, 0.0f);
        g.setColour(colour);
        a.draw(g, juce::AffineTransform::translation(baseline));
    }
}

Stats stats()
{
    auto& c = cache();
    const std::lock_guard lock(c.mutex);
    return {c.map.size(), c.made, c.draws};
}

float width(const juce::Font& font, const juce::String& s)
{
    auto& c = cache();
    if (!c.enabled.load(std::memory_order_relaxed)) {
        return juce::GlyphArrangement::getStringWidth(font, s);
    }
    WidthKey key{s, font};
    {
        const std::lock_guard lock(c.mutex);
        if (const auto it = c.widths.find(key); it != c.widths.end()) {
            return it->second;
        }
    }
    const float w = juce::GlyphArrangement::getStringWidth(font, s);
    const std::lock_guard lock(c.mutex);
    if (c.widths.size() >= keep_entries) {
        c.widths.clear(); // strings that come and go (meter numbers): start again
    }
    c.widths.emplace(std::move(key), w);
    return w;
}

void clear()
{
    auto& c = cache();
    const std::lock_guard lock(c.mutex);
    c.map.clear();
    c.widths.clear();
}

void set_enabled(bool on)
{
    cache().enabled.store(on, std::memory_order_relaxed);
    if (!on) {
        clear();
    }
}

bool enabled() { return cache().enabled.load(std::memory_order_relaxed); }

} // namespace pun::app::text_cache
