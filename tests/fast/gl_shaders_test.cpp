// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The visuals on OpenGL ES (issue #274, ADR 0320): GL_VERSION read on both
// kinds of context, and the shaders' ES forms (version, precision, in / out,
// texture(), the out colour). UI model test, no GL context.

#include <pun/ui/gl_shaders.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>

using pun::ui::gl::gles_shader;
using pun::ui::gl::GlVersion;
using pun::ui::gl::parse_gl_version;
using pun::ui::gl::ShaderStage;

namespace {
bool has(const std::string& s, const std::string& part)
{
    return s.find(part) != std::string::npos;
}
} // namespace

TEST_CASE("GL_VERSION read on desktop and OpenGL ES contexts", "[visuals][gl]")
{
    CHECK(parse_gl_version("4.6.0 NVIDIA 551.23") == GlVersion{4, 6, false});
    CHECK(parse_gl_version("3.3 (Core Profile) Mesa 24.0.5") == GlVersion{3, 3, false});
    CHECK(parse_gl_version("2.1 Metal - 88") == GlVersion{2, 1, false});
    CHECK(parse_gl_version("OpenGL ES 3.2 V@0615.0 (GIT@c4cd1, I0e0fc6db) (Date:03/22/22)") == GlVersion{3, 2, true});
    CHECK(parse_gl_version("OpenGL ES 3.0 (ANGLE 2.1.0 git hash: f2b3a9d)") == GlVersion{3, 0, true});
    CHECK(parse_gl_version("OpenGL ES 2.0 build 1.13@4850385") == GlVersion{2, 0, true});
    CHECK(parse_gl_version("OpenGL ES-CM 1.1") == GlVersion{1, 1, true});
    CHECK(parse_gl_version("?") == GlVersion{0, 0, false});
    CHECK(parse_gl_version("") == GlVersion{0, 0, false});
}

TEST_CASE("the visuals' shaders on OpenGL ES 3: GLSL ES 3.00 with highp floats", "[visuals][gl]")
{
    const std::string vertex = gles_shader("attribute vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n",
                                           ShaderStage::vertex, 3);
    CHECK(vertex.rfind("#version 300 es\n", 0) == 0); // the first line
    CHECK(has(vertex, "precision highp float;"));
    CHECK(has(vertex, "in vec2 position;"));
    CHECK_FALSE(has(vertex, "attribute"));

    const std::string fragment =
        gles_shader("uniform sampler2D t;\nvarying vec2 uv;\nvoid main() { float texture2Dx = 1.0; "
                    "gl_FragColor = texture2D(t, uv) * texture2Dx; }\n",
                    ShaderStage::fragment, 3);
    CHECK(fragment.rfind("#version 300 es\n", 0) == 0);
    CHECK(has(fragment, "precision highp float;"));
    CHECK(has(fragment, "out vec4 pun_frag_colour;"));
    CHECK(has(fragment, "in vec2 uv;"));
    CHECK(has(fragment, "pun_frag_colour = texture(t, uv)"));
    CHECK(has(fragment, "texture2Dx")); // whole words only
    CHECK_FALSE(has(fragment, "gl_FragColor"));
    CHECK_FALSE(has(fragment, "varying"));
}

TEST_CASE("the visuals' shaders on an OpenGL ES 2 context: GLSL ES 1.00 with a float precision", "[visuals][gl]")
{
    const std::string body = "varying vec2 uv;\nvoid main() { gl_FragColor = texture2D(t, uv); }\n";
    const std::string fragment = gles_shader(body, ShaderStage::fragment, 2);
    CHECK_FALSE(has(fragment, "#version"));
    CHECK(has(fragment, "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;"));
    CHECK(has(fragment, body)); // otherwise as written
    CHECK(gles_shader("attribute vec2 p;", ShaderStage::vertex, 2) == "attribute vec2 p;");
}
