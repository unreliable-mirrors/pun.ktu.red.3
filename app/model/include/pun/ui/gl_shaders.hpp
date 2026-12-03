// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The visuals' GL context on OpenGL ES (Android, issue #274, ADR 0320).
//
// - parse_gl_version(): GL_VERSION's numbers and whether it is ES. Desktop
//   strings start with the numbers ("4.6.0 NVIDIA 551.23"); ES ones with
//   "OpenGL ES" ("OpenGL ES 3.2 V@0615.0", "OpenGL ES 3.0 (ANGLE ...)"), which
//   a parse of the leading number reads as 0.
// - gles_shader(): the visuals' shaders, written in GLSL 1.10 style
//   (attribute / varying / texture2D / gl_FragColor, as JUCE's own), for an
//   ES context. JUCE's OpenGLHelpers::translate* only translates from a 3.2
//   context and adds no float precision, which an ES fragment shader must
//   have. ES 3: "#version 300 es", `precision highp float` (the shader's
//   hashes and pixel coordinates need 32-bit floats; ES 3 fragment shaders
//   always have highp), in / out, texture(), an out colour. ES 2 (an EGL
//   context may come back 2.0): GLSL ES 1.00 as written, with highp where
//   the fragment shader has it, else mediump.
//
// Pure: tested without a GL context.

#include <string>
#include <string_view>

namespace pun::ui::gl {

struct GlVersion {
    int major = 0;
    int minor = 0;
    bool es = false;
    friend bool operator==(const GlVersion&, const GlVersion&) = default;
};

[[nodiscard]] GlVersion parse_gl_version(std::string_view version);

enum class ShaderStage { vertex, fragment };

// The fragment shader's out colour on ES 3.
inline constexpr std::string_view es3_frag_colour = "pun_frag_colour";

[[nodiscard]] std::string gles_shader(std::string_view source, ShaderStage stage, int es_major);

} // namespace pun::ui::gl
