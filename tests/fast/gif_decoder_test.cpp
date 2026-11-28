// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The VISUALS' GIF decoder (issue #89, ADR 0076): frames composed with
// transparency and the disposal methods, interlacing, monochrome (Rec. 601
// luma), fitted to 512 x 512, sampled down to 256 frames, flashes found;
// files over 16 MB, not GIFs and broken ones refused; the shipped GIF 01.

#include <pun/ui/gif_decoder.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <fstream>
#include <iterator>

namespace gif = pun::ui::gif;

namespace {

std::vector<std::uint8_t> solid(int w, int h, std::uint8_t index)
{
    return std::vector<std::uint8_t>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), index);
}

const std::vector<std::uint32_t> grey4{0x000000u, 0x555555u, 0xaaaaaau, 0xffffffu};

} // namespace

TEST_CASE("gif: fit size, frame sampling and downscale", "[visuals][gif]")
{
    CHECK(gif::fit_size(200, 154) == gif::Size{200, 154});
    CHECK(gif::fit_size(1024, 512) == gif::Size{512, 256});
    CHECK(gif::fit_size(300, 2000) == gif::Size{77, 512});
    CHECK(gif::fit_size(0, 10) == gif::Size{1, 1});

    CHECK(gif::sample_frames(3).size() == 3);
    const auto s = gif::sample_frames(1000, 256);
    REQUIRE(s.size() == 256);
    CHECK(s.front() == 0);
    CHECK(s[1] == 3);  // 1000 / 256 apart, evenly
    CHECK(s.back() == 996);
    CHECK(std::is_sorted(s.begin(), s.end()));

    // A 4 x 2 image of two halves, averaged to 2 x 1.
    const std::vector<std::uint8_t> img{0, 100, 200, 255, 0, 100, 200, 255};
    const auto d = gif::downscale(img, 4, 2, {2, 1});
    REQUIRE(d.size() == 2);
    CHECK(d[0] == 50);
    CHECK(d[1] == 228);
}

TEST_CASE("gif: two frames decode to luminance with transparency and disposal", "[visuals][gif]")
{
    // 8 x 4, palette black, dark grey, light grey, white (Rec. 601: 0, 85, 170, 255).
    gif::EncodeFrame a;
    a.indices = solid(8, 4, 1);
    a.disposal = 1; // keep
    gif::EncodeFrame b;
    b.indices = solid(4, 2, 3);
    b.left = 2;
    b.top = 1;
    b.w = 4;
    b.h = 2;
    b.indices[0] = 0; // transparent: frame 1 shows through
    b.transparent = 0;
    b.disposal = 2; // restore to background after
    gif::EncodeFrame c;
    c.indices = solid(2, 2, 2);
    c.w = 2;
    c.h = 2;
    const auto bytes = gif::encode_for_tests(8, 4, grey4, {a, b, c});
    const auto r = gif::decode(bytes);
    REQUIRE(r.error == gif::Error::none);
    REQUIRE(r.frames);
    const auto& f = *r.frames;
    CHECK(f.width == 8);
    CHECK(f.height == 4);
    CHECK(f.source_frames == 3);
    REQUIRE(f.count() == 3);
    const auto px = [&](std::size_t frame, int x, int y) { return f.frames[frame][static_cast<std::size_t>(y * 8 + x)]; };
    CHECK(px(0, 0, 0) == 85);
    CHECK(px(1, 2, 1) == 85);  // transparent: frame 1's dark grey
    CHECK(px(1, 3, 1) == 255);
    CHECK(px(1, 0, 0) == 85);
    // Frame 2: frame 1's 4 x 2 went back to the background (0, dark); the
    // rest of frame 1 stays; the new 2 x 2 at the corner.
    CHECK(px(2, 0, 0) == 170);
    CHECK(px(2, 3, 1) == 0);
    CHECK(px(2, 7, 3) == 85);
    CHECK(f.delays_ms[0] == 100);
}

TEST_CASE("gif: restore-to-previous disposal and interlaced rows", "[visuals][gif]")
{
    gif::EncodeFrame a;
    a.indices = solid(4, 9, 1);
    gif::EncodeFrame b;
    b.indices = solid(4, 9, 3);
    b.disposal = 3; // back to frame 1 after
    gif::EncodeFrame c;
    c.indices = solid(1, 1, 2);
    c.w = 1;
    c.h = 1;
    // Interlaced: each row its own index so the order shows.
    gif::EncodeFrame d;
    d.interlaced = true;
    d.indices.resize(4 * 9);
    for (int y = 0; y < 9; ++y) {
        for (int x = 0; x < 4; ++x) {
            d.indices[static_cast<std::size_t>(y * 4 + x)] = static_cast<std::uint8_t>(y % 4);
        }
    }
    const auto r = gif::decode(gif::encode_for_tests(4, 9, grey4, {a, b, c, d}));
    REQUIRE(r.frames);
    const auto& f = *r.frames;
    REQUIRE(f.count() == 4);
    CHECK(f.frames[1][5] == 255);
    CHECK(f.frames[2][0] == 170);  // the new pixel
    CHECK(f.frames[2][5] == 85);   // frame 2 undone: frame 1 again
    for (int y = 0; y < 9; ++y) {
        CHECK(f.frames[3][static_cast<std::size_t>(y * 4)] == std::vector<std::uint8_t>{0, 85, 170, 255}[static_cast<std::size_t>(y % 4)]);
    }
}

TEST_CASE("gif: flashes between frames are found, cyclically", "[visuals][gif]")
{
    gif::EncodeFrame dark;
    dark.indices = solid(8, 8, 0);
    gif::EncodeFrame light = dark;
    light.indices = solid(8, 8, 3);
    gif::EncodeFrame grey = dark;
    grey.indices = solid(8, 8, 1);
    const auto r = gif::decode(gif::encode_for_tests(8, 8, grey4, {dark, light, light, grey}));
    REQUIRE(r.frames);
    const auto& fl = r.frames->flash;
    REQUIRE(fl.size() == 4);
    CHECK(fl[0] == true);  // grey (85) -> dark (0): over 51
    CHECK(fl[1] == true);  // dark -> light
    CHECK(fl[2] == false); // light -> light
    CHECK(fl[3] == true);  // light -> grey

    // Only a few pixels changing is not a flash.
    std::vector<std::uint8_t> x(100, 0), y(100, 0);
    for (int i = 0; i < 25; ++i) {
        y[static_cast<std::size_t>(i)] = 255;
    }
    CHECK_FALSE(gif::is_flash(x, y));
    y[25] = 255;
    CHECK(gif::is_flash(x, y));
}

TEST_CASE("gif: big canvases are fitted to 512, long GIFs sampled to 256 frames", "[visuals][gif]")
{
    gif::EncodeFrame a;
    a.indices = solid(1024, 64, 3);
    const auto big = gif::decode(gif::encode_for_tests(1024, 64, grey4, {a}));
    REQUIRE(big.frames);
    CHECK(big.frames->width == 512);
    CHECK(big.frames->height == 32);
    CHECK(big.frames->source_width == 1024);
    CHECK(big.frames->frames[0][0] == 255);

    std::vector<gif::EncodeFrame> many;
    for (int i = 0; i < 300; ++i) {
        gif::EncodeFrame f;
        f.indices = solid(2, 2, static_cast<std::uint8_t>(i % 4));
        many.push_back(f);
    }
    const auto r = gif::decode(gif::encode_for_tests(2, 2, grey4, many));
    REQUIRE(r.frames);
    CHECK(r.frames->source_frames == 300);
    CHECK(r.frames->count() == 256);
    // The kept frames are the sampled ones: frame i of 256 is source i * 300 / 256.
    CHECK(r.frames->frames[1][0] == 85);   // source 1
    CHECK(r.frames->frames[255][0] == 170); // source 298
}

TEST_CASE("gif: refused files say why", "[visuals][gif]")
{
    CHECK(gif::decode(std::vector<std::uint8_t>{'P', 'N', 'G', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}).error == gif::Error::not_gif);
    CHECK(gif::decode(std::vector<std::uint8_t>{}).error == gif::Error::not_gif);

    std::vector<std::uint8_t> huge(gif::max_file_bytes + 1, 0);
    std::copy_n("GIF89a", 6, huge.begin());
    CHECK(gif::decode(huge).error == gif::Error::too_big);
    CHECK(gif::error_message(gif::Error::too_big) == "GIF TOO BIG \xc2\xb7 16 MB MAX");

    // A canvas past 4096 px.
    gif::EncodeFrame a;
    a.indices = solid(1, 1, 1);
    a.w = 1;
    a.h = 1;
    auto wide = gif::encode_for_tests(1, 1, grey4, {a});
    wide[6] = 0x01;
    wide[7] = 0x20; // 8193 px wide
    CHECK(gif::decode(wide).error == gif::Error::too_big);

    // Header only: no frame.
    const auto bytes = gif::encode_for_tests(4, 4, grey4, {});
    CHECK(gif::decode(bytes).error == gif::Error::broken);

    // Truncated in the second frame: the first stands.
    gif::EncodeFrame b;
    b.indices = solid(4, 4, 2);
    auto two = gif::encode_for_tests(4, 4, grey4, {b, b});
    two.resize(two.size() - 6);
    const auto cut = gif::decode(two);
    REQUIRE(cut.frames);
    CHECK(cut.frames->count() >= 1);
    CHECK(cut.frames->frames[0][0] == 170);
}

#ifdef PUN_ASSETS_DIR
TEST_CASE("gif: the shipped default GIF 01 decodes within the limits", "[visuals][gif]")
{
    std::ifstream in(std::string(PUN_ASSETS_DIR) + "/visuals/defaults/01.gif", std::ios::binary);
    REQUIRE(in);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto r = gif::decode(bytes);
    REQUIRE(r.error == gif::Error::none);
    REQUIRE(r.frames);
    CHECK(r.frames->width <= 512);
    CHECK(r.frames->height <= 512);
    CHECK(r.frames->count() >= 2);
    CHECK(r.frames->count() <= 256);
    // Not one flat colour: the picture is there.
    const auto& f0 = r.frames->frames[0];
    const auto [lo, hi] = std::minmax_element(f0.begin(), f0.end());
    CHECK(*hi - *lo > 100);
}
#endif
