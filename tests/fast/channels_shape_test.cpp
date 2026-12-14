// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHANNELS in SHAPE (issue #295, ADR 0337, 0338), the plain part: the
// control's choices (STEREO / L / R / MONO), its readout and cycling, per
// sound (A and B each their own); hidden and unavailable for a mono sample,
// a keymap and an oscillator; its place at 1280 and 1920 (44 px targets, the
// pages as before); on the LOOP panel as a choice; its learn name in the
// mapping list; the wave drawn from the channels played (L, R, the mean).

#include <pun/engine/keymap.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundChannels;
using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;
using pun::ui::ShapeGroup;
using pun::ui::ShapeSoundView;

namespace {

constexpr double rate = 48000.0;

// L a ramp up to 0.8, R a constant -0.4: each side and their mean tell apart.
std::shared_ptr<const Sample> stereo(std::int64_t frames)
{
    std::vector<float> l(static_cast<std::size_t>(frames));
    std::vector<float> r(static_cast<std::size_t>(frames), -0.4f);
    for (std::int64_t i = 0; i < frames; ++i) {
        l[static_cast<std::size_t>(i)] = 0.8f * static_cast<float>(i) / static_cast<float>(frames - 1);
    }
    return Sample::make_stereo(rate, l, r);
}

std::shared_ptr<const Sample> mono(std::int64_t frames)
{
    return Sample::make_mono(rate, std::vector<float>(static_cast<std::size_t>(frames), 0.3f));
}

SamplerZone zone_of(std::shared_ptr<const Sample> s)
{
    SamplerZone z;
    z.source = s;
    z.sample = s;
    return z;
}

const pun::ui::ShapeCtlState& at(const pun::ui::ShapeCtlStates& s, ShapeCtl c)
{
    return s[static_cast<std::size_t>(c)];
}

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

bool overlaps(const pun::ui::Rect& a, const pun::ui::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

} // namespace

TEST_CASE("channels: STEREO / L / R / MONO, read out and cycled, per sound", "[ui][shape][channels]")
{
    using pun::ui::shape_ctl_choices;
    CHECK(shape_ctl_choices(ShapeCtl::channels) == std::vector<std::string>{"STEREO", "L", "R", "MONO"});
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::channels).kind == pun::ui::CtlKind::choice);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::channels).label == "Channels");
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::channels).width >= pun::ui::min_target_px);

    pun::ui::ShapeCtlContext c;
    auto z = zone_of(stereo(48000));
    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::channels).index == 0); // STEREO, the default
    CHECK(at(s, ShapeCtl::channels).reason.empty());

    // A tap steps on: L, R, MONO, back to STEREO; the shape follows, and so
    // does the readout.
    int index = 0;
    const std::vector<SoundChannels> expect{SoundChannels::left, SoundChannels::right, SoundChannels::mono,
                                            SoundChannels::stereo};
    for (const auto want : expect) {
        index = pun::ui::next_choice(index, 4);
        z = pun::ui::set_shape_choice(z, ShapeCtl::channels, index, c);
        CHECK(z.shape.channels == want);
        s = pun::ui::shape_ctl_states(z, {}, c);
        CHECK(at(s, ShapeCtl::channels).index == static_cast<int>(want));
        CHECK(shape_ctl_choices(ShapeCtl::channels)[static_cast<std::size_t>(at(s, ShapeCtl::channels).index)] ==
              pun::engine::sound_channels_name(want));
    }
    // Out of range lands on the last.
    CHECK(pun::ui::set_shape_choice(z, ShapeCtl::channels, 9, c).shape.channels == SoundChannels::mono);

    // B has its own: set with the controls on B, A's stays.
    z.b.source = stereo(24000);
    z.b.sample = z.b.source;
    z.shape.channels = SoundChannels::left;
    c.target = SoundSlot::b;
    z = pun::ui::set_shape_choice(z, ShapeCtl::channels, 2, c);
    CHECK(z.b.shape.channels == SoundChannels::right);
    CHECK(z.shape.channels == SoundChannels::left);
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::channels).index == 2);
    c.target = SoundSlot::a;
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::channels).index == 1);
}

TEST_CASE("channels: a mono sample, a keymap and an oscillator have none", "[ui][shape][channels]")
{
    pun::ui::ShapeCtlContext c;
    // A stereo sample shows it.
    const auto st = zone_of(stereo(4800));
    const auto sv = pun::ui::shape_sound_view(st, SoundSlot::a);
    CHECK(sv.stereo);
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::channels, EnvView::amp, sv));

    // A mono sample: hidden, unavailable, a choice changes nothing.
    auto m = zone_of(mono(4800));
    const auto mv = pun::ui::shape_sound_view(m, SoundSlot::a);
    CHECK_FALSE(mv.stereo);
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::channels, EnvView::amp, mv));
    CHECK(at(pun::ui::shape_ctl_states(m, {}, c), ShapeCtl::channels).reason == "MONO SAMPLE");
    CHECK(pun::ui::set_shape_choice(m, ShapeCtl::channels, 1, c).shape.channels == SoundChannels::stereo);
    // A stereo A with a mono B: shown for A, not for B.
    auto ab = st;
    ab.b.source = mono(4800);
    ab.b.sample = ab.b.source;
    CHECK(pun::ui::shape_sound_view(ab, SoundSlot::a).stereo);
    CHECK_FALSE(pun::ui::shape_sound_view(ab, SoundSlot::b).stereo);

    // A keymap: no CHANNELS (ADR 0338: its zones play STEREO).
    std::vector<pun::engine::KeymapZone> zones(1);
    zones[0].sample = stereo(4800);
    zones[0].key_lo = 36;
    zones[0].key_hi = 72;
    zones[0].root_key = 60;
    SamplerZone km;
    km.keymap = pun::engine::Keymap::make(std::move(zones));
    REQUIRE(km.keymap != nullptr);
    const auto kv = pun::ui::shape_sound_view(km, SoundSlot::a);
    CHECK(kv.keymap);
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::channels, EnvView::amp, kv));
    CHECK(at(pun::ui::shape_ctl_states(km, {}, c), ShapeCtl::channels).reason == "KEYMAP");
    CHECK(pun::ui::set_shape_choice(km, ShapeCtl::channels, 3, c).shape.channels == SoundChannels::stereo);

    // An oscillator.
    const auto osc = pun::ui::with_osc(st, SoundSlot::a);
    const auto ov = pun::ui::shape_sound_view(osc, SoundSlot::a);
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::channels, EnvView::amp, ov));
    CHECK(at(pun::ui::shape_ctl_states(osc, {}, c), ShapeCtl::channels).reason == "OSC");

    // No sound.
    CHECK(at(pun::ui::shape_ctl_states(SamplerZone{}, {}, c), ShapeCtl::channels).reason == "NO SOUND");
}

TEST_CASE("channels: its place at 1280 and 1920, 44 px, the pages as before", "[ui][shape][channels]")
{
    ShapeSoundView sv{};
    sv.stereo = true;
    for (const bool b : {false, true}) {
        for (const auto& [w, h] : {std::pair{960, 372}, std::pair{1440, 652}}) {
            INFO("width " << w << " B " << b);
            const auto area = pun::ui::layout_shape(w, h, b).controls;
            const auto first = pun::ui::layout_shape_controls(area, 0, EnvView::amp, sv);
            int seen = 0;
            for (int p = 0; p < first.pages; ++p) {
                const auto l = pun::ui::layout_shape_controls(area, p, EnvView::amp, sv);
                if (!l.shown[idx(ShapeCtl::channels)]) {
                    continue;
                }
                ++seen;
                const auto r = l.rects[idx(ShapeCtl::channels)];
                CHECK(r.w >= pun::ui::min_target_px);
                CHECK(r.h - pun::ui::shape_ctl::label_h >= pun::ui::min_target_px);
                CHECK(r.x >= area.x);
                CHECK(r.right() <= area.right());
                CHECK(r.bottom() <= area.bottom());
                if (l.pages > 1) {
                    CHECK_FALSE(overlaps(r, l.page_button));
                }
                for (std::size_t j = 0; j < pun::ui::shape_ctl_count; ++j) {
                    if (j != idx(ShapeCtl::channels) && l.shown[j]) {
                        CHECK_FALSE(overlaps(r, l.rects[j]));
                    }
                }
                // Before WARP, in its row: the WARP strip (to WARP's right)
                // never covers it.
                const auto warp = l.rects[idx(ShapeCtl::warp)];
                CHECK(warp.y == r.y);
                CHECK(r.right() < warp.x);
            }
            CHECK(seen == 1);
        }
    }
    // 1920: one page, three rows; CHANNELS after the new A's SAVE SOUND.
    const auto big = pun::ui::layout_shape_controls(pun::ui::layout_shape(1440, 652, false).controls, 0, EnvView::amp, sv);
    CHECK(big.pages == 1);
    CHECK(big.rows == 3);
    CHECK(big.rects[idx(ShapeCtl::channels)].y == big.rects[idx(ShapeCtl::save_sound)].y);
    CHECK(big.rects[idx(ShapeCtl::channels)].x > big.rects[idx(ShapeCtl::save_sound)].right());
    // 1280 A alone: two rows a page (a third page for the pitch envelope,
    // issue #334); CHANNELS starts page 2.
    const auto area = pun::ui::layout_shape(960, 372, false).controls;
    const auto p1 = pun::ui::layout_shape_controls(area, 0, EnvView::amp, sv);
    CHECK(p1.pages == 3);
    CHECK(p1.rows == 2);
    CHECK_FALSE(p1.shown[idx(ShapeCtl::channels)]);
    const auto p2 = pun::ui::layout_shape_controls(area, 1, EnvView::amp, sv);
    REQUIRE(p2.shown[idx(ShapeCtl::channels)]);
    CHECK(p2.rects[idx(ShapeCtl::channels)].x == area.x);
    CHECK(p2.rects[idx(ShapeCtl::channels)].y == p2.rects[idx(ShapeCtl::tape_on)].y);
    // The third row still fits beside the page button: the filter's last tile.
    CHECK(p2.rects[idx(ShapeCtl::filter_env)].right() <= p2.page_button.x);
    // A mono sample: its place left empty, nothing else moves.
    const auto m = pun::ui::layout_shape_controls(area, 1, EnvView::amp, ShapeSoundView{});
    CHECK_FALSE(m.shown[idx(ShapeCtl::channels)]);
    CHECK(m.rects[idx(ShapeCtl::tape_on)] == p2.rects[idx(ShapeCtl::tape_on)]);
}

TEST_CASE("channels: on the LOOP panel as a choice of four; learned as a press", "[ui][shape][channels]")
{
    ShapeSoundView sv{};
    sv.stereo = true;
    std::vector<std::string> names;
    for (const auto c : pun::ui::shape_group_controls(ShapeGroup::loop, EnvView::amp, sv)) {
        names.push_back(pun::ui::shape_action_name(c));
    }
    CHECK(names == std::vector<std::string>{"shape_direction", "shape_loop", "shape_crossfade", "shape_channels"});
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::channels) == pun::ui::KnobControlKind::choice(4));
    // Not for a mono sample.
    names.clear();
    for (const auto c : pun::ui::shape_group_controls(ShapeGroup::loop, EnvView::amp, ShapeSoundView{})) {
        names.push_back(pun::ui::shape_action_name(c));
    }
    CHECK(std::find(names.begin(), names.end(), "shape_channels") == names.end());
    CHECK(pun::ui::shape_section_group(pun::ui::CtlSection::channels) == ShapeGroup::loop);

    // MIDI learn: "shape_channels", a press (steps the choice), in the
    // mapping list as SHAPE CHANNELS.
    CHECK(pun::ui::shape_action_name(ShapeCtl::channels) == "shape_channels");
    const auto a = pun::ui::parse_shape_action("shape_channels");
    REQUIRE(a);
    CHECK(a->ctl == ShapeCtl::channels);
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_channels"));
    const auto words = pun::ui::app_action_words("shape_channels");
    CHECK(words.known);
    CHECK(words.text.find("CHANNELS") != std::string::npos);
    CHECK(words.text.find("SHAPE") != std::string::npos);
}

TEST_CASE("channels: the wave is drawn from the channels played", "[ui][shape][channels]")
{
    const auto s = stereo(4096);
    using pun::ui::wave_channels;
    CHECK(wave_channels(*s, SoundChannels::left) == SoundChannels::left);
    CHECK(wave_channels(*mono(16), SoundChannels::left) == SoundChannels::stereo); // a mono sample: as is

    // The last bucket's peaks: STEREO folds both (-0.4 .. 0.8), L the ramp's
    // end, R the constant, MONO their mean.
    const auto last = [&](SoundChannels ch) {
        const auto o = pun::ui::build_overview(*s, ch);
        REQUIRE_FALSE(o.levels.empty());
        return o.levels.front().back();
    };
    const auto top = [&](SoundChannels ch) {
        const auto o = pun::ui::build_overview(*s, ch);
        return o.levels.back().front(); // the whole sound
    };
    CHECK(top(SoundChannels::stereo).lo == Approx(-0.4f));
    CHECK(top(SoundChannels::stereo).hi == Approx(0.8f));
    CHECK(top(SoundChannels::left).lo == Approx(0.0f));
    CHECK(top(SoundChannels::left).hi == Approx(0.8f));
    CHECK(top(SoundChannels::right).lo == Approx(-0.4f));
    CHECK(top(SoundChannels::right).hi == Approx(-0.4f));
    CHECK(top(SoundChannels::mono).lo == Approx(-0.2f));
    CHECK(top(SoundChannels::mono).hi == Approx(0.2f));
    CHECK(last(SoundChannels::mono).hi == Approx(0.2f));

    // The sound as SHAPE shows it carries what is drawn; the tag says it.
    auto z = zone_of(s);
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).channels == SoundChannels::stereo);
    CHECK(pun::ui::wave_channels_tag(SoundChannels::stereo).empty());
    z.shape.channels = SoundChannels::right;
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).channels == SoundChannels::right);
    CHECK(pun::ui::wave_channels_tag(SoundChannels::right) == "R ON BOTH");
    // Alone, the line under the wave says it.
    const auto line = [](const SamplerZone& zone) {
        return pun::ui::shape_readout(
            zone, {pun::ui::shape_sound(zone, SoundSlot::a), pun::ui::shape_sound(zone, SoundSlot::b)}, {}, false);
    };
    CHECK(line(z).ends_with("  R ON BOTH"));
    CHECK(line(zone_of(s)).find("ON BOTH") == std::string::npos);
    CHECK(pun::ui::wave_channels_tag(SoundChannels::left) == "L ON BOTH");
    CHECK(pun::ui::wave_channels_tag(SoundChannels::mono) == "MONO L+R");
    auto m = zone_of(mono(4800));
    m.shape.channels = SoundChannels::left; // ignored by a mono sample
    CHECK(pun::ui::shape_sound(m, SoundSlot::a).channels == SoundChannels::stereo);

    // The peaks worker keeps a pyramid per sound and channels.
    pun::ui::WavePeaks peaks;
    CHECK(peaks.overview(s, SoundChannels::left) == nullptr); // asked for
    CHECK(peaks.get(s, 64, SoundChannels::right) == nullptr);
    REQUIRE(peaks.wait_idle(std::chrono::seconds(10)));
    const auto ol = peaks.overview(s, SoundChannels::left);
    REQUIRE(ol != nullptr);
    CHECK(ol->levels.back().front().lo == Approx(0.0f));
    const auto cr = peaks.get(s, 64, SoundChannels::right);
    REQUIRE(cr != nullptr);
    CHECK(cr->channels == SoundChannels::right);
    CHECK(cr->peaks.front().hi == Approx(-0.4f));
    CHECK(peaks.overview(s, SoundChannels::stereo) == nullptr); // another pyramid: asked for now
    REQUIRE(peaks.wait_idle(std::chrono::seconds(10)));
    CHECK(peaks.overview(s, SoundChannels::stereo)->levels.back().front().lo == Approx(-0.4f));
}
