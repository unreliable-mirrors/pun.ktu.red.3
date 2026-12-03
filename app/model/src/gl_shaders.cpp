// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/gl_shaders.hpp>

#include <cctype>

namespace pun::ui::gl {

namespace {

// Every whole-word `from` in `s` replaced by `to`.
std::string replace_word(std::string s, std::string_view from, std::string_view to)
{
    const auto is_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    std::size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        const bool starts = at == 0 || !is_word(s[at - 1]);
        const bool ends = at + from.size() >= s.size() || !is_word(s[at + from.size()]);
        if (starts && ends) {
            s.replace(at, from.size(), to);
            at += to.size();
        } else {
            at += from.size();
        }
    }
    return s;
}

int number_at(std::string_view s, std::size_t& at)
{
    int n = 0;
    bool any = false;
    while (at < s.size() && std::isdigit(static_cast<unsigned char>(s[at])) != 0) {
        n = n * 10 + (s[at] - '0');
        ++at;
        any = true;
    }
    return any ? n : -1;
}

} // namespace

GlVersion parse_gl_version(std::string_view version)
{
    GlVersion v;
    constexpr std::string_view es_prefix = "OpenGL ES";
    if (version.substr(0, es_prefix.size()) == es_prefix) {
        v.es = true;
        version.remove_prefix(es_prefix.size());
    }
    // The first "<major>.<minor>" (an ES profile may come first: "-CM 1.1").
    for (std::size_t i = 0; i < version.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(version[i])) == 0) {
            continue;
        }
        std::size_t at = i;
        const int major = number_at(version, at);
        if (at < version.size() && version[at] == '.') {
            ++at;
            const int minor = number_at(version, at);
            if (minor >= 0) {
                v.major = major;
                v.minor = minor;
                return v;
            }
        }
        i = at;
    }
    return v;
}

std::string gles_shader(std::string_view source, ShaderStage stage, int es_major)
{
    std::string body(source);
    if (es_major >= 3) {
        std::string head = "#version 300 es\nprecision highp float;\n";
        if (stage == ShaderStage::vertex) {
            body = replace_word(std::move(body), "attribute", "in");
            body = replace_word(std::move(body), "varying", "out");
        } else {
            head += "out vec4 " + std::string(es3_frag_colour) + ";\n";
            body = replace_word(std::move(body), "varying", "in");
            body = replace_word(std::move(body), "texture2D", "texture");
            body = replace_word(std::move(body), "gl_FragColor", es3_frag_colour);
        }
        return head + body;
    }
    if (stage == ShaderStage::vertex) {
        return body; // vertex shaders default to highp
    }
    return "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n" + body;
}

} // namespace pun::ui::gl
