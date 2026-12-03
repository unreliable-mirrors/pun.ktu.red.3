// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Visuals.h"

#include "PunVisuals.h"
#include "TextCache.h"
#include "Theme.h"

#include <pun/platform/settings_file.hpp>
#include <pun/ui/gl_shaders.hpp>
#include <pun/ui/note_name.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

namespace pun::app {

namespace vis = ui::visuals;

namespace {

#if JUCE_OPENGL_ES
// Issue #274 (ADR 0320): OpenGL ES 3 has no timer queries in its core API;
// the GL_EXT_disjoint_timer_query extension has them (most Android GPUs).
// Its GL_TIME_ELAPSED_EXT goes through the core glBeginQuery / glEndQuery,
// and the 64-bit result through its glGetQueryObjectui64vEXT, looked up in
// context_created (null without the extension: no GPU time). A result is
// thrown away when the GPU was "disjoint" meanwhile (a frequency change, a
// power state: the extension's GL_GPU_DISJOINT_EXT).
constexpr GLenum GL_TIME_ELAPSED = 0x88BF;   // GL_TIME_ELAPSED_EXT
constexpr GLenum gl_gpu_disjoint = 0x8FBB;   // GL_GPU_DISJOINT_EXT
using GetQueryObjectui64v = void (*)(GLuint, GLenum, GLuint64*);
GetQueryObjectui64v glGetQueryObjectui64v = nullptr;
#endif

juce::String str(std::string_view s)
{
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

double now_ms()
{
    return juce::Time::getMillisecondCounterHiRes();
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

ui::Rect to_rect(const juce::Rectangle<int>& r)
{
    return {r.getX(), r.getY(), r.getWidth(), r.getHeight()};
}

} // namespace

// ---------------------------------------------------------------------------
// The default GIFs

namespace default_gifs {

namespace {
int slot_of(const char* filename)
{
    // "01.gif" .. "10.gif"
    if (filename == nullptr || filename[0] < '0' || filename[0] > '9' || filename[1] < '0' || filename[1] > '9') {
        return -1;
    }
    const int n = (filename[0] - '0') * 10 + (filename[1] - '0');
    return n >= 1 && n <= vis::default_slots ? n - 1 : -1;
}
} // namespace

std::array<bool, vis::default_slots> available()
{
    std::array<bool, vis::default_slots> out{};
    for (int i = 0; i < PunVisuals::namedResourceListSize; ++i) {
        const int slot = slot_of(PunVisuals::originalFilenames[i]);
        if (slot >= 0) {
            out[static_cast<std::size_t>(slot)] = true;
        }
    }
    return out;
}

std::span<const std::uint8_t> bytes(int slot)
{
    for (int i = 0; i < PunVisuals::namedResourceListSize; ++i) {
        if (slot_of(PunVisuals::originalFilenames[i]) == slot) {
            int size = 0;
            const char* data = PunVisuals::getNamedResource(PunVisuals::namedResourceList[i], size);
            if (data != nullptr && size > 0) {
                return {reinterpret_cast<const std::uint8_t*>(data), static_cast<std::size_t>(size)};
            }
        }
    }
    return {};
}

} // namespace default_gifs

// ---------------------------------------------------------------------------
// GifLoader

GifLoader::GifLoader() : juce::Thread("gif loader")
{
    startThread(juce::Thread::Priority::low);
}

GifLoader::~GifLoader()
{
    signalThreadShouldExit();
    wake_.signal();
    stopThread(4000);
}

std::uint64_t GifLoader::load(int slot, const juce::File& file)
{
    std::uint64_t id = 0;
    {
        const std::lock_guard lock(mutex_);
        id = next_id_++;
        request_ = Request{id, slot, file};
        busy_ = true;
    }
    wake_.signal();
    return id;
}

std::optional<GifLoader::Done> GifLoader::poll()
{
    const std::lock_guard lock(mutex_);
    if (done_.empty()) {
        return std::nullopt;
    }
    auto d = std::move(done_.front());
    done_.pop_front();
    return d;
}

bool GifLoader::wait_idle(int timeout_ms)
{
    const double until = now_ms() + timeout_ms;
    while (busy_.load() && now_ms() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return !busy_.load();
}

void GifLoader::run()
{
    while (!threadShouldExit()) {
        std::optional<Request> r;
        {
            const std::lock_guard lock(mutex_);
            r = request_;
            request_.reset();
            if (!r) {
                busy_ = false;
            }
        }
        if (!r) {
            wake_.wait(200);
            continue;
        }
        const double start = now_ms();
        Done d;
        d.id = r->id;
        d.slot = r->slot;
        ui::gif::Result result;
        if (r->slot >= 0) {
            result = ui::gif::decode(default_gifs::bytes(r->slot));
            if (default_gifs::bytes(r->slot).empty()) {
                result.error = ui::gif::Error::broken;
            }
        } else {
            d.path = r->file.getFullPathName();
            if (!r->file.existsAsFile()) {
                result.error = ui::gif::Error::broken;
            } else if (r->file.getSize() > static_cast<juce::int64>(ui::gif::max_file_bytes)) {
                result.error = ui::gif::Error::too_big; // not even read
            } else {
                juce::MemoryBlock data;
                if (r->file.loadFileAsData(data)) {
                    result = ui::gif::decode(
                        std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(data.getData()), data.getSize()));
                } else {
                    result.error = ui::gif::Error::broken;
                }
            }
        }
        d.error = result.error;
        if (result.frames) {
            d.frames = std::make_shared<const ui::gif::Frames>(std::move(*result.frames));
        }
        d.ms = now_ms() - start;
        const std::lock_guard lock(mutex_);
        done_.push_back(std::move(d));
        if (!request_) {
            busy_ = false;
        }
    }
}

// ---------------------------------------------------------------------------
// VisualsRenderer

namespace {

// The full-screen quad; each area is a scissor of it.
const char* const vertex_shader = R"(
attribute vec2 position;
void main()
{
    gl_Position = vec4(position, 0.0, 1.0);
}
)";

// The same maths as ui::visuals::mask_value(), shade(), block_sample() and
// render() (app/model/src/visuals.cpp), per pixel; coordinates in the
// frame's pixels, top left 0, 0.
const char* const fragment_shader = R"(
uniform sampler2D cur_tex;
uniform sampler2D prev_tex;
uniform vec4 area;
uniform vec4 img;
uniform vec2 gif_size;
uniform float frame_h;
uniform float layers;
uniform float level[16];
uniform vec3 layer_rgb[16];
uniform vec3 accent;
uniform float bands;
uniform float band_y[8];
uniform float spark;
uniform float spark_seed;
uniform float seed;
uniform float step_y;
uniform float rest;
uniform float look;
uniform float block;
uniform float shift;
uniform float brightness;
uniform float have_gif;
uniform vec3 bg;

float perm(float x) { return mod((x * 34.0 + 1.0) * x, 289.0); }
float hash289(float a, float b, float c)
{
    float h = perm(mod(a, 289.0));
    h = perm(h + mod(b, 289.0));
    h = perm(h + mod(c, 289.0));
    return h / 289.0;
}
float b2(float x, float y) { return fract(0.5 * x + 0.75 * y * y); }
float bayer4(float x, float y)
{
    x = mod(x, 4.0);
    y = mod(y, 4.0);
    return b2(floor(x * 0.5), floor(y * 0.5)) * 0.25 + b2(x, y);
}
float lum_at(sampler2D t, float sx, float sy)
{
    float px = clamp(floor((sx - img.x + 0.5) / img.z * gif_size.x), 0.0, gif_size.x - 1.0);
    float py = clamp(floor((sy - img.y + 0.5) / img.w * gif_size.y), 0.0, gif_size.y - 1.0);
    return floor(texture2D(t, vec2((px + 0.5) / gif_size.x, (py + 0.5) / gif_size.y)).r * 255.0 + 0.5);
}
void main()
{
    float gx = floor(gl_FragCoord.x);
    float gy = floor(frame_h - gl_FragCoord.y);
    float x = gx - area.x;
    float y = gy - area.y;
    float w = area.z;
    float h = area.w;
    // ADR 0201: every track a layer across the full width, sharing the
    // column's jitter; the tints of the layers covering the pixel add.
    float jitter = 0.6 + 0.4 * hash289(x, seed, 7.0);
    float jh = jitter * h;
    float up = h - 1.0 - y;
    vec3 sum = vec3(0.0);
    bool lit = false;
    for (int i = 0; i < 16; ++i) {
        if (float(i) < layers && up < level[i] * jh) {
            sum += layer_rgb[i];
            lit = true;
        }
    }
    if (!lit) {
        sum = accent;
    }
    float half_h = max(1.0, floor(h / 96.0));
    for (int i = 0; i < 8; ++i) {
        if (float(i) < bands && abs(y - floor(band_y[i] * h)) <= half_h) {
            lit = true;
        }
    }
    if (!lit && spark > 0.0 && hash289(gx, gy, spark_seed) < spark) {
        lit = true;
    }
    if (!lit && step_y >= 0.0 && y == floor(step_y * h)) {
        lit = true;
    }
    bool on_grid = mod(gx + gy, 2.0) < 0.5;
    float m = lit ? (on_grid ? 1.0 : 0.4) : (on_grid ? rest : 0.0);
    float v = 0.0;
    if (m > 0.0 && have_gif > 0.5) {
        float sx = gx;
        float sy = gy;
        if (look > 1.5) {
            float off = shift > 0.5 ? floor(block * 0.5) : 0.0;
            sx = img.x + floor((gx - img.x + off) / block) * block + floor(block * 0.5) - off;
            sy = img.y + floor((gy - img.y + off) / block) * block + floor(block * 0.5) - off;
        }
        float l = lum_at(cur_tex, sx, sy) / 255.0;
        if (look < 0.5) {
            v = l > bayer4(gx, gy) + 1.0 / 32.0 ? 1.0 : 0.0;
        } else if (look < 1.5) {
            float q = floor(l * 4.0 + 0.5) / 4.0;
            float p = floor(lum_at(prev_tex, sx, sy) / 255.0 * 4.0 + 0.5) / 4.0 * 0.4;
            v = max(q, p);
            if (abs(mod(gy, 3.0) - 2.0) < 0.5) {
                v *= 0.25;
            }
        } else {
            v = floor(l * 4.0 + 0.5) / 4.0;
        }
    }
    float k = v * m * brightness;
    gl_FragColor = vec4(clamp(bg + (sum - bg) * k, 0.0, 1.0), 1.0);
}
)";

std::array<float, 3> rgb_of(std::uint32_t c)
{
    return {static_cast<float>((c >> 16) & 0xFF) / 255.0f, static_cast<float>((c >> 8) & 0xFF) / 255.0f,
            static_cast<float>(c & 0xFF) / 255.0f};
}

} // namespace

VisualsRenderer::~VisualsRenderer() = default;

void VisualsRenderer::set_scene(Scene scene)
{
    const std::lock_guard lock(mutex_);
    scene_ = std::move(scene);
    ++scene_serial_;
}

std::uint64_t VisualsRenderer::scene_serial()
{
    const std::lock_guard lock(mutex_);
    return scene_serial_;
}

juce::String VisualsRenderer::info() const
{
    return info_;
}

void VisualsRenderer::context_created(juce::OpenGLContext& context)
{
    using namespace juce::gl;
    const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const juce::String v = version != nullptr ? juce::String(version) : juce::String("?");
    // Issue #274: "OpenGL ES 3.2 ..." on Android (parse_gl_version reads both).
    const auto gl = ui::gl::parse_gl_version(v.toStdString());
    const int major = gl.major;
    const int minor = gl.minor;
    red_format_ = major >= 3;
    bool vertex_arrays = false;
#if JUCE_OPENGL_ES
    glGetQueryObjectui64v = nullptr;
    if (major >= 3 && juce::OpenGLHelpers::isExtensionSupported("GL_EXT_disjoint_timer_query")) {
        glGetQueryObjectui64v = reinterpret_cast<GetQueryObjectui64v>(
            juce::OpenGLHelpers::getExtensionFunction("glGetQueryObjectui64vEXT"));
    }
    timer_queries_ = glGetQueryObjectui64v != nullptr;
    vertex_arrays = major >= 3; // an EGL context may come back ES 2.0
    // JUCE translates its GLSL 1.10 style only from a 3.2 context, and adds no
    // float precision: the ES forms are ours (gl_shaders.hpp).
    const auto vertex = ui::gl::gles_shader(vertex_shader, ui::gl::ShaderStage::vertex, major);
    const auto fragment = ui::gl::gles_shader(fragment_shader, ui::gl::ShaderStage::fragment, major);
    program_ = std::make_unique<juce::OpenGLShaderProgram>(context);
    const bool ok = program_->addVertexShader(juce::String(vertex)) &&
                    program_->addFragmentShader(juce::String(fragment)) && program_->link();
#else
    timer_queries_ = (major > 3 || (major == 3 && minor >= 3)) && glGenQueries != nullptr &&
                     glGetQueryObjectui64v != nullptr;
    vertex_arrays = glGenVertexArrays != nullptr;
    program_ = std::make_unique<juce::OpenGLShaderProgram>(context);
    const bool ok = program_->addVertexShader(juce::OpenGLHelpers::translateVertexShaderToV3(vertex_shader)) &&
                    program_->addFragmentShader(juce::OpenGLHelpers::translateFragmentShaderToV3(fragment_shader)) &&
                    program_->link();
#endif
    juce::ignoreUnused(minor);
    info_ = "GL " + v + (red_format_ ? ", R8 textures" : ", luminance textures") +
            (timer_queries_ ? ", timer queries" : ", no timer queries");
    if (!ok) {
        info_ << ", shader failed: " << program_->getLastError();
        program_.reset();
        failed_ = true;
        return;
    }
    const float quad[] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};
    if (vertex_arrays) {
        glGenVertexArrays(1, &vao_);
    }
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    if (timer_queries_) {
        glGenQueries(static_cast<GLsizei>(queries_.size()), queries_.data());
        query_used_.fill(false);
    }
    ready_ = true;
}

void VisualsRenderer::context_closing()
{
    using namespace juce::gl;
    if (!textures_.empty()) {
        glDeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
    }
    if (!uploading_.empty()) {
        glDeleteTextures(static_cast<GLsizei>(uploading_.size()), uploading_.data());
    }
    textures_.clear();
    uploading_.clear();
    textures_gif_.reset();
    uploading_gif_.reset();
    if (vbo_ != 0) {
        glDeleteBuffers(1, &vbo_);
        vbo_ = 0;
    }
    if (vao_ != 0) {
        glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    if (timer_queries_) {
        glDeleteQueries(static_cast<GLsizei>(queries_.size()), queries_.data());
    }
    program_.reset();
    ready_ = false;
    uploaded_ = 0;
}

void VisualsRenderer::upload_some()
{
    using namespace juce::gl;
    if (uploading_gif_ == nullptr) {
        return;
    }
    // A few frames per display frame: a 256-frame GIF goes up in 16 frames,
    // the old one running meanwhile (no hitch on the GL thread).
    constexpr std::size_t per_frame = 16;
    const auto& f = *uploading_gif_;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (std::size_t n = 0; n < per_frame && uploading_.size() < f.count(); ++n) {
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        const auto& px = f.frames[uploading_.size()];
        glTexImage2D(GL_TEXTURE_2D, 0, red_format_ ? static_cast<GLint>(GL_R8) : static_cast<GLint>(GL_LUMINANCE), f.width, f.height, 0,
                     red_format_ ? static_cast<GLenum>(GL_RED) : static_cast<GLenum>(GL_LUMINANCE), GL_UNSIGNED_BYTE,
                     px.data());
        uploading_.push_back(t);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (uploading_.size() >= f.count()) {
        if (!textures_.empty()) {
            glDeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
        }
        textures_ = std::move(uploading_);
        uploading_.clear();
        textures_gif_ = std::move(uploading_gif_);
        uploading_gif_.reset();
        uploaded_ = textures_.size();
    }
}

void VisualsRenderer::request_capture(std::uint64_t min_serial)
{
    capture_min_serial_ = min_serial;
    capture_wanted_ = true;
}

std::optional<juce::Image> VisualsRenderer::take_capture()
{
    const std::lock_guard lock(mutex_);
    auto out = std::move(capture_);
    capture_.reset();
    return out;
}

void VisualsRenderer::draw_area(const vis::Area& a, float scale, int frame_h_px, bool have_gif)
{
    using namespace juce::gl;
    auto& p = *program_;
    const auto px = [scale](int v) { return static_cast<float>(std::lround(static_cast<float>(v) * scale)); };
    const float ax = px(a.area.x);
    const float ay = px(a.area.y);
    const float aw = std::max(1.0f, px(a.area.right()) - ax);
    const float ah = std::max(1.0f, px(a.area.bottom()) - ay);
    const auto set1 = [&](const char* name, float v) {
        const GLint loc = p.getUniformIDFromName(name);
        if (loc >= 0) {
            glUniform1f(loc, v);
        }
    };
    const auto set4 = [&](const char* name, float a0, float a1, float a2, float a3) {
        const GLint loc = p.getUniformIDFromName(name);
        if (loc >= 0) {
            glUniform4f(loc, a0, a1, a2, a3);
        }
    };
    set4("area", ax, ay, aw, ah);
    set4("img", px(a.image.x), px(a.image.y), std::max(1.0f, px(a.image.right()) - px(a.image.x)),
         std::max(1.0f, px(a.image.bottom()) - px(a.image.y)));
    set1("frame_h", static_cast<float>(frame_h_px));
    set1("layers", static_cast<float>(std::clamp(a.mask.layers, 1, vis::layers_max)));
    if (const GLint loc = p.getUniformIDFromName("level"); loc >= 0) {
        glUniform1fv(loc, vis::layers_max, a.mask.level.data());
    }
    std::array<float, 3 * vis::layers_max> rgb{};
    for (std::size_t i = 0; i < static_cast<std::size_t>(vis::layers_max); ++i) {
        const auto c = rgb_of(vis::layer_rgb(a.colour, a.mask.colour[i], static_cast<int>(i)));
        rgb[i * 3] = c[0];
        rgb[i * 3 + 1] = c[1];
        rgb[i * 3 + 2] = c[2];
    }
    if (const GLint loc = p.getUniformIDFromName("layer_rgb"); loc >= 0) {
        glUniform3fv(loc, vis::layers_max, rgb.data());
    }
    if (const GLint loc = p.getUniformIDFromName("accent"); loc >= 0) {
        const auto c = rgb_of(vis::accent_rgb(a.colour));
        glUniform3f(loc, c[0], c[1], c[2]);
    }
    set1("bands", static_cast<float>(std::min(a.mask.bands, vis::bands_max)));
    if (const GLint loc = p.getUniformIDFromName("band_y"); loc >= 0) {
        glUniform1fv(loc, vis::bands_max, a.mask.band_y.data());
    }
    set1("spark", a.mask.spark);
    set1("spark_seed", a.mask.spark_seed);
    set1("seed", a.mask.seed);
    set1("step_y", a.mask.step_y);
    set1("rest", a.mask.rest);
    set1("look", static_cast<float>(a.look));
    set1("block", static_cast<float>(std::max(1, a.block)));
    set1("shift", static_cast<float>(a.shift));
    set1("brightness", a.brightness);
    set1("have_gif", have_gif ? 1.0f : 0.0f);
    glScissor(static_cast<GLint>(ax), static_cast<GLint>(static_cast<float>(frame_h_px) - ay - ah),
              static_cast<GLsizei>(aw), static_cast<GLsizei>(ah));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void VisualsRenderer::render(juce::OpenGLContext&, int frame_width, int frame_height)
{
    using namespace juce::gl;
    Scene scene;
    std::uint64_t serial = 0;
    {
        const std::lock_guard lock(mutex_);
        scene = scene_;
        serial = scene_serial_;
    }
    GLint vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, vp);
    const auto bg = rgb_of(vis::background_rgb);
    glClearColor(bg[0], bg[1], bg[2], 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!ready_ || program_ == nullptr || frame_height <= 0 || frame_width <= 0) {
        return;
    }

    // The GIF's textures: a new GIF goes up a few frames at a time.
    if (scene.gif != textures_gif_ && scene.gif != uploading_gif_) {
        if (!uploading_.empty()) {
            glDeleteTextures(static_cast<GLsizei>(uploading_.size()), uploading_.data());
            uploading_.clear();
        }
        uploading_gif_ = scene.gif;
        if (scene.gif == nullptr && !textures_.empty()) {
            glDeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
            textures_.clear();
            textures_gif_.reset();
            uploaded_ = 0;
        }
    }
    upload_some();
    if (scene.areas.empty()) {
        return;
    }

    // The GPU time of the last measured draw, when it is in.
    if (timer_queries_) {
        for (std::size_t i = 0; i < queries_.size(); ++i) {
            if (!query_used_[i]) {
                continue;
            }
            GLuint available = 0; // the uiv form: OpenGL ES 3 has no glGetQueryObjectiv
            glGetQueryObjectuiv(queries_[i], GL_QUERY_RESULT_AVAILABLE, &available);
            if (available != 0) {
                GLuint64 ns = 0;
                glGetQueryObjectui64v(queries_[i], GL_QUERY_RESULT, &ns);
                bool valid = true;
#if JUCE_OPENGL_ES
                GLint disjoint = 0; // issue #274: the GPU's clock jumped meanwhile
                glGetIntegerv(gl_gpu_disjoint, &disjoint);
                valid = disjoint == 0;
#endif
                if (valid) {
                    gpu_ms_ = static_cast<double>(ns) / 1.0e6;
                    gpu_samples_.fetch_add(1);
                }
                query_used_[i] = false;
            }
        }
    }
    const bool timing = timer_queries_ && !query_used_[query_next_];
    const std::size_t query = query_next_;
    if (timing) {
        glBeginQuery(GL_TIME_ELAPSED, queries_[query]);
    }

    const float scale = static_cast<float>(vp[3]) / static_cast<float>(frame_height);
    const bool have_gif = !textures_.empty() && textures_gif_ != nullptr;
    program_->use();
    if (vao_ != 0) {
        glBindVertexArray(vao_);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const GLint position = glGetAttribLocation(program_->getProgramID(), "position");
    if (position >= 0) {
        glEnableVertexAttribArray(static_cast<GLuint>(position));
        glVertexAttribPointer(static_cast<GLuint>(position), 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    }
    glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    if (have_gif) {
        const std::size_t n = textures_.size();
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, textures_[scene.prev % n]);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, textures_[scene.frame % n]);
        if (const GLint loc = program_->getUniformIDFromName("gif_size"); loc >= 0) {
            glUniform2f(loc, static_cast<float>(textures_gif_->width), static_cast<float>(textures_gif_->height));
        }
    }
    if (const GLint loc = program_->getUniformIDFromName("cur_tex"); loc >= 0) {
        glUniform1i(loc, 0);
    }
    if (const GLint loc = program_->getUniformIDFromName("prev_tex"); loc >= 0) {
        glUniform1i(loc, 1);
    }
    if (const GLint loc = program_->getUniformIDFromName("bg"); loc >= 0) {
        glUniform3f(loc, bg[0], bg[1], bg[2]);
    }
    for (const auto& a : scene.areas) {
        draw_area(a, scale, vp[3], have_gif);
    }
    glDisable(GL_SCISSOR_TEST);
    if (position >= 0) {
        glDisableVertexAttribArray(static_cast<GLuint>(position));
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (vao_ != 0) {
        glBindVertexArray(0);
    }
    glUseProgram(0);
    if (timing) {
        glEndQuery(GL_TIME_ELAPSED);
        query_used_[query] = true;
        query_next_ = (query_next_ + 1) % queries_.size();
    }

    // Issue #205: a capture waits for a render of the scene it asked for.
    if (serial >= capture_min_serial_.load() && capture_wanted_.exchange(false) && vp[2] > 0 && vp[3] > 0) {
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(vp[2]) * static_cast<std::size_t>(vp[3]) * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, vp[2], vp[3], GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
        juce::Image image(juce::Image::RGB, vp[2], vp[3], false, juce::SoftwareImageType());
        {
            juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
            for (int y = 0; y < vp[3]; ++y) {
                const auto* src = buf.data() + static_cast<std::size_t>(vp[3] - 1 - y) * static_cast<std::size_t>(vp[2]) * 4;
                for (int x = 0; x < vp[2]; ++x) {
                    data.setPixelColour(x, y, juce::Colour(src[x * 4], src[x * 4 + 1], src[x * 4 + 2]));
                }
            }
        }
        const std::lock_guard lock(mutex_);
        capture_ = image;
    }
}

// ---------------------------------------------------------------------------
// VisualsComponent

VisualsComponent::VisualsComponent(bool full) : full_(full)
{
    setInterceptsMouseClicks(false, false); // the visuals never look or act pressable (0076)
    setOpaque(true);
}

void VisualsComponent::set_gpu(bool gpu)
{
    if (gpu != gpu_) {
        gpu_ = gpu;
        setOpaque(!gpu);
        image_dirty_ = true;
        repaint();
    }
}

void VisualsComponent::set_picture(const GifFrames& gif, std::size_t frame, std::size_t prev,
                                   std::vector<vis::Area> areas)
{
    if (gif == gif_ && frame == frame_ && prev == prev_ && areas == areas_) {
        return;
    }
    gif_ = gif;
    frame_ = frame;
    prev_ = prev;
    areas_ = std::move(areas);
    image_dirty_ = true;
    if (!gpu_) {
        repaint();
    }
}

juce::Rectangle<int> VisualsComponent::patch() const
{
    const int w = std::min(getWidth() - 12, 170);
    const int h = std::min(96, std::max(32, getHeight() / 6 / 16 * 16));
    return {6, 6, std::max(0, w), h};
}

void VisualsComponent::set_words(const std::deque<std::string>& lines, bool show, const std::string& next)
{
    std::vector<juce::String> words;
    words.reserve(lines.size());
    for (const auto& l : lines) {
        words.push_back(str(l));
    }
    next_word_ = str(next);
    if (words != words_ || show != show_words_) {
        words_ = std::move(words);
        show_words_ = show;
        repaint(patch());
    }
}

void VisualsComponent::set_note(const juce::String& note)
{
    if (note != note_) {
        note_ = note;
        repaint();
    }
}

void VisualsComponent::paint(juce::Graphics& g)
{
    if (!gpu_) {
        const int w = getWidth();
        const int h = getHeight();
        if (w <= 0 || h <= 0) {
            return;
        }
        if (image_dirty_ || image_.getWidth() != w || image_.getHeight() != h) {
            if (image_.getWidth() != w || image_.getHeight() != h) {
                image_ = juce::Image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
            }
            juce::Image::BitmapData data(image_, juce::Image::BitmapData::writeOnly);
            const int stride = data.lineStride / 4;
            auto* base = reinterpret_cast<std::uint32_t*>(data.data);
            for (int y = 0; y < h; ++y) {
                std::fill_n(base + static_cast<std::ptrdiff_t>(y) * stride, w, 0xFF000000u | vis::background_rgb);
            }
            for (const auto& a : areas_) {
                // The area in this component's pixels, clipped to it.
                const auto local = to_juce(a.area).translated(-getX(), -getY()).getIntersection(getLocalBounds());
                if (local.isEmpty()) {
                    continue;
                }
                auto clipped = a;
                clipped.area = to_rect(local.translated(getX(), getY()));
                // Keep the lanes and the mask's geometry of the whole area: render the
                // whole area into a scratch buffer only when it is clipped.
                if (clipped.area == a.area) {
                    vis::render(gif_.get(), frame_, prev_, a,
                                base + static_cast<std::ptrdiff_t>(local.getY()) * stride + local.getX(), stride);
                } else {
                    std::vector<std::uint32_t> scratch(static_cast<std::size_t>(a.area.w) * static_cast<std::size_t>(a.area.h));
                    vis::render(gif_.get(), frame_, prev_, a, scratch.data(), a.area.w);
                    const int ox = local.getX() + getX() - a.area.x;
                    const int oy = local.getY() + getY() - a.area.y;
                    for (int y = 0; y < local.getHeight(); ++y) {
                        std::copy_n(scratch.data() + static_cast<std::ptrdiff_t>(oy + y) * a.area.w + ox, local.getWidth(),
                                    base + static_cast<std::ptrdiff_t>(local.getY() + y) * stride + local.getX());
                    }
                }
            }
            image_dirty_ = false;
        }
        g.drawImageAt(image_, 0, 0);
    }
    if (note_.isNotEmpty()) {
        const auto c = theme::dim(theme::lavender);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, note_, getLocalBounds().withSizeKeepingCentre(getWidth(), 24), juce::Justification::centred,
                         true, c);
    }
    if (show_words_ && !words_.empty()) {
        // The track words: terminal lines on their own dark patch (0076).
        const auto p = patch();
        g.setColour(theme::background);
        g.fillRect(p);
        g.setFont(theme::font(11.0f));
        const int rows = std::max(1, p.getHeight() / 16);
        const int first = std::max(0, static_cast<int>(words_.size()) - rows);
        int y = p.getY() + p.getHeight() - 16 * std::min(rows, static_cast<int>(words_.size()));
        for (int i = first; i < static_cast<int>(words_.size()); ++i) {
            const auto& line = words_[static_cast<std::size_t>(i)];
            const auto c = line.startsWith("BAR") ? theme::green : theme::lavender;
            text_cache::draw(g, line, juce::Rectangle<int>(p.getX() + 4, y, p.getWidth() - 6, 16),
                             juce::Justification::centredLeft, false, c);
            y += 16;
        }
        // The next bar line, at any row (the rows are whole pixels apart).
        text_cache::prepare(g, next_word_, juce::Rectangle<int>(p.getX() + 4, p.getBottom() - 16, p.getWidth() - 6, 16),
                            juce::Justification::centredLeft, false, theme::green);
    }
    (void)full_;
}

// ---------------------------------------------------------------------------
// VisStripComponent

namespace {

// The learn tag at a part's bottom right (as MASTER's, 0052).
void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    if (tag.isEmpty()) {
        theme::unlearned_tag(g, box, label); // one cached picture (issue #150)
        return;
    }
    g.setFont(theme::font(10.0f));
    g.setColour(theme::lavender);
    g.fillRect(box);
    text_cache::draw(g, label, box, juce::Justification::centred, false, theme::background);
}

// A tile: filled when selected, framed otherwise; dashed when it waits for the bar.
void tile(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& text, bool lit, bool pending, float size,
          juce::Colour colour = theme::green)
{
    if (lit && !pending) {
        g.setColour(colour);
        g.fillRect(r);
    } else if (pending) {
        g.setColour(colour);
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
    } else {
        theme::draw_frame(g, r, colour);
    }
    g.setFont(theme::font(size));
    text_cache::draw(g, text, r.reduced(4, 2), juce::Justification::centred, true,
                     lit && !pending ? theme::background : colour);
}

} // namespace

VisStripComponent::VisStripComponent()
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}

void VisStripComponent::set_look(const Look& look)
{
    if (!(look == look_)) {
        const bool relayout = look.right != look_.right;
        look_ = look;
        if (relayout) {
            resized();
        }
        repaint();
    }
}

void VisStripComponent::resized()
{
    layout_ = vis::layout_vis_strip(look_.right > 0 ? look_.right : getWidth());
}

void VisStripComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setColour(theme::dim(theme::green));
    g.fillRect(0, getHeight() - 1, getWidth(), 1);
    for (std::size_t i = 0; i < vis::vis_part_count; ++i) {
        paint_part(g, static_cast<vis::VisPart>(i));
    }
    if (look_.learn) {
        for (std::size_t i = 0; i < vis::vis_part_count; ++i) {
            const auto part = static_cast<vis::VisPart>(i);
            if (const auto a = vis::part_action(part)) {
                learn_box(g, to_juce(layout_.parts[i]), look_.tags[i], look_.learn_target == vis::action_name(*a));
            }
        }
    }
}

void VisStripComponent::paint_part(juce::Graphics& g, vis::VisPart part) const
{
    using P = vis::VisPart;
    const auto r = to_juce(layout_[part]);
    const auto& s = look_.shown;
    const bool c = layout_.compact;
    const float f = c ? 12.0f : 13.0f;
    switch (part) {
    case P::label:
        g.setColour(theme::lavender);
        g.fillRect(r);
        g.setFont(theme::font(f));
        text_cache::draw(g, c ? "VIS" : "VISUALS", r, juce::Justification::centred, false, theme::background);
        break;
    case P::gif_prev: tile(g, r, "<", false, false, 16.0f); break;
    case P::gif_next: tile(g, r, ">", false, false, 16.0f); break;
    case P::gif: {
        if (look_.pending) {
            g.setColour(theme::green);
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
        } else {
            theme::draw_frame(g, r, look_.picker_open ? theme::lavender : theme::green);
        }
        auto in = r.reduced(6, 3);
        g.setFont(theme::font(f));
        text_cache::draw(g, look_.gif_name, in.removeFromTop(20), juce::Justification::centredLeft, true, theme::green);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, look_.gif_detail, in, juce::Justification::centredLeft, true, theme::lavender);
        break;
    }
    case P::look_1bit: tile(g, r, "1-BIT", s.look == vis::Look::one_bit, look_.pending, f); break;
    case P::look_crt: tile(g, r, "CRT", s.look == vis::Look::crt, look_.pending, f); break;
    case P::look_block: tile(g, r, c ? "BLK" : "BLOCK", s.look == vis::Look::block, look_.pending, f); break;
    case P::rate_half: tile(g, r, "x1/2", s.rate == vis::Rate::half, false, f); break;
    case P::rate_one: tile(g, r, "x1", s.rate == vis::Rate::one, false, f); break;
    case P::rate_two: tile(g, r, "x2", s.rate == vis::Rate::two, false, f); break;
    case P::intensity: {
        for (int n = 1; n <= vis::intensity_steps; ++n) {
            const auto seg = to_juce(vis::intensity_segment(layout_, n));
            if (n <= s.intensity) {
                g.setColour(theme::green);
                g.fillRect(seg);
            } else {
                theme::draw_frame(g, seg, theme::dim(theme::green));
            }
        }
        const auto last = to_juce(vis::intensity_segment(layout_, vis::intensity_steps));
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, juce::String(s.intensity * 10) + "%",
                         juce::Rectangle<int>(last.getRight() + 4, r.getY(), r.getRight() - last.getRight() - 4, r.getHeight()),
                         juce::Justification::centredLeft, false, theme::green);
        break;
    }
    case P::colour_track: tile(g, r, c ? "TRK" : "TRACK", s.colour == vis::ColourSource::track, false, f); break;
    case P::colour_mono: tile(g, r, "MONO", s.colour == vis::ColourSource::mono, false, f); break;
    case P::colour_palette: tile(g, r, c ? "PAL" : "PALETTE", s.colour == vis::ColourSource::palette, false, f); break;
    case P::calm: tile(g, r, "CALM", s.calm, false, f); break;
    case P::on: tile(g, r, s.on ? "ON" : "OFF", s.on, false, f); break;
    case P::done: tile(g, r, "DONE", false, false, f); break;
    case P::count: break;
    }
}

void VisStripComponent::mouseDown(const juce::MouseEvent& e)
{
    const auto p = e.getPosition();
    for (std::size_t i = 0; i < vis::vis_part_count; ++i) {
        if (to_juce(layout_.parts[i]).contains(p)) {
            if (on_part) {
                on_part(static_cast<vis::VisPart>(i), p.x);
            }
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// VisPickerComponent

VisPickerComponent::VisPickerComponent()
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}

void VisPickerComponent::set_rows(std::vector<Row> rows)
{
    if (rows != rows_) {
        rows_ = std::move(rows);
        repaint();
    }
}

void VisPickerComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const auto& row = rows_[i];
        const juce::Rectangle<int> r(0, static_cast<int>(i) * vis::picker_row, getWidth(), vis::picker_row);
        const juce::Colour ink = !row.available ? theme::dim(theme::green) : row.load ? theme::green : theme::green;
        if (row.current) {
            g.setColour(theme::green);
            g.fillRect(r);
        }
        if (row.load || (i > 0 && rows_[i - 1].available != row.available && !row.available)) {
            g.setColour(theme::green);
            g.fillRect(r.getX(), r.getY(), r.getWidth(), 1);
        }
        const auto text = row.current ? theme::background : ink;
        g.setFont(theme::font(13.0f));
        text_cache::draw(g, row.name, r.reduced(10, 0), juce::Justification::centredLeft, true, text);
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, row.detail, r.reduced(10, 0), juce::Justification::centredRight, true,
                         row.current ? theme::background : theme::lavender);
    }
    theme::draw_frame(g, getLocalBounds(), theme::green);
}

void VisPickerComponent::mouseDown(const juce::MouseEvent& e)
{
    const int row = e.getPosition().y / vis::picker_row;
    if (row >= 0 && row < static_cast<int>(rows_.size()) && rows_[static_cast<std::size_t>(row)].available && on_pick) {
        on_pick(static_cast<std::size_t>(row));
    }
}

// ---------------------------------------------------------------------------
// VisualsController

VisualsController::VisualsController(ui::ViewModel& model, Options options)
    : model_(model), options_(std::move(options)), left_(false), right_(false), full_(true)
{
    control_.set_available(default_gifs::available());
    demo_t0_ = now_ms(); // the demo's music starts now (as the frame's overlay)
    load_settings();
    if (options_.demo) {
        const auto& d = *options_.demo;
        auto s = control_.settings();
        s.look = d.look;
        s.colour = d.colour;
        s.calm = d.calm;
        s.on = !d.off;
        control_.set(s);
        if (d.frozen) {
            budget_.set_level(vis::GpuBudget::Level::frozen, now_ms());
        }
        strip_open_ = d.strip;
        picker_open_ = d.picker;
    }
    strip_.setVisible(strip_open_);
    picker_.setVisible(picker_open_);
    full_.setVisible(false);
    strip_.on_part = [this](vis::VisPart part, int x) { strip_part(part, x); };
    picker_.on_pick = [this](std::size_t row) {
        const auto& rows = picker_.rows();
        if (row >= rows.size()) {
            return;
        }
        if (rows[row].load) {
            open_picker(false);
            if (on_open_file) {
                on_open_file();
            }
            return;
        }
        const auto choices = control_.choices();
        // Rows: the 10 default slots, then the loaded files.
        vis::GifChoice choice;
        if (row < static_cast<std::size_t>(vis::default_slots)) {
            choice.slot = static_cast<int>(row);
        } else {
            const std::size_t i = row - static_cast<std::size_t>(vis::default_slots);
            if (i >= control_.loaded().size()) {
                return;
            }
            choice.slot = -1;
            choice.path = control_.loaded()[i];
        }
        if (control_.pick(choice, model_.state().transport.playing)) {
            settings_dirty_ = true;
            settings_changed_ms_ = now_ms_;
        }
        open_picker(false);
        update_strip(now_ms_);
    };
}

VisualsController::~VisualsController()
{
    if (settings_dirty_) {
        save_settings();
    }
}

void VisualsController::load_settings()
{
    if (options_.settings_file == juce::File()) {
        return;
    }
    const platform::SettingsFile file(options_.settings_file);
    const auto xml = file.load();
    if (xml == nullptr || !xml->hasTagName("VISUALS")) {
        return;
    }
    vis::Settings s;
    s.slot = std::clamp(xml->getIntAttribute("slot", 0), -1, vis::default_slots - 1);
    s.path = xml->getStringAttribute("path").toStdString();
    if (const auto l = vis::parse_look(xml->getStringAttribute("look").toStdString())) {
        s.look = *l;
    }
    if (const auto r = vis::parse_rate(xml->getStringAttribute("rate").toStdString())) {
        s.rate = *r;
    }
    if (const auto c = vis::parse_colour(xml->getStringAttribute("colour").toStdString())) {
        s.colour = *c;
    }
    s.intensity = std::clamp(xml->getIntAttribute("intensity", 6), 1, vis::intensity_steps);
    s.calm = xml->getBoolAttribute("calm", false);
    s.on = xml->getBoolAttribute("on", true);
    for (const auto& p : juce::StringArray::fromTokens(xml->getStringAttribute("loaded"), "|", "")) {
        if (p.isNotEmpty() && juce::File(p).existsAsFile()) {
            control_.add_loaded(p.toStdString());
        }
    }
    if (s.slot < 0 && (s.path.empty() || !juce::File(str(s.path)).existsAsFile())) {
        s.slot = 0; // the file went: back to GIF 01
        s.path.clear();
    }
    if (s.slot >= 0 && !control_.available()[static_cast<std::size_t>(s.slot)]) {
        s.slot = 0;
    }
    control_.set(s);
}

void VisualsController::save_settings()
{
    settings_dirty_ = false;
    if (options_.settings_file == juce::File() || options_.demo) {
        return; // a demo never overwrites the user's choice
    }
    const auto& s = control_.settings();
    juce::XmlElement xml("VISUALS");
    xml.setAttribute("slot", s.slot);
    xml.setAttribute("path", str(s.path));
    xml.setAttribute("look", str(vis::look_key(s.look)));
    xml.setAttribute("rate", str(vis::rate_key(s.rate)));
    xml.setAttribute("intensity", s.intensity);
    xml.setAttribute("colour", str(vis::colour_key(s.colour)));
    xml.setAttribute("calm", s.calm);
    xml.setAttribute("on", s.on);
    juce::StringArray loaded;
    for (const auto& p : control_.loaded()) {
        loaded.add(str(p));
    }
    xml.setAttribute("loaded", loaded.joinIntoString("|"));
    (void)options_.settings_file.getParentDirectory().createDirectory();
    (void)platform::SettingsFile(options_.settings_file).save(xml);
}

juce::String VisualsController::gif_name(const vis::Settings& s) const
{
    if (s.slot >= 0) {
        return "GIF " + juce::String(s.slot + 1).paddedLeft('0', 2);
    }
    return juce::File(str(s.path)).getFileNameWithoutExtension().toUpperCase();
}

void VisualsController::set_layout(juce::Rectangle<int> left, juce::Rectangle<int> right, bool fullscreen,
                                   juce::Rectangle<int> window, int strip_right)
{
    left_area_ = left;
    right_area_ = right;
    fullscreen_ = fullscreen;
    window_ = window;
    strip_right_ = strip_right;
    left_.setBounds(left);
    right_.setBounds(right);
    full_.setBounds(window);
    left_.setVisible(!fullscreen && !left.isEmpty());
    right_.setVisible(!fullscreen && !right.isEmpty());
    full_.setVisible(fullscreen);
    strip_.setBounds(0, 0, std::max(0, strip_right), 48);
    update_strip(now_ms_);
    last_scene_ = {}; // redraw the areas at their new places
}

void VisualsController::set_gl_ready(bool ready)
{
    gl_ready_ = ready;
    const bool gpu = ready && !snapshot_;
    left_.set_gpu(gpu);
    right_.set_gpu(gpu);
    full_.set_gpu(gpu);
}

void VisualsController::begin_cpu_snapshot()
{
    snapshot_ = true;
    set_gl_ready(gl_ready_);
}

void VisualsController::end_cpu_snapshot()
{
    snapshot_ = false;
    set_gl_ready(gl_ready_);
}

void VisualsController::open_strip(bool open)
{
    strip_open_ = open;
    if (!open) {
        open_picker(false);
    }
    strip_.setVisible(open);
    if (open) {
        strip_.toFront(false);
    }
    update_strip(now_ms_);
}

void VisualsController::open_picker(bool open)
{
    picker_open_ = open && strip_open_;
    update_picker();
    picker_.setVisible(picker_open_);
    if (picker_open_) {
        picker_.toFront(false);
    }
    update_strip(now_ms_);
}

bool VisualsController::escape()
{
    if (picker_open_) {
        open_picker(false);
        return true;
    }
    if (strip_open_) {
        open_strip(false);
        return true;
    }
    return false;
}

void VisualsController::update_picker()
{
    std::vector<VisPickerComponent::Row> rows;
    const auto& shown = control_.shown();
    const auto& avail = control_.available();
    for (int i = 0; i < vis::default_slots; ++i) {
        VisPickerComponent::Row r;
        r.name = "GIF " + juce::String(i + 1).paddedLeft('0', 2);
        r.available = avail[static_cast<std::size_t>(i)];
        r.current = shown.slot == i;
        r.detail = !r.available ? juce::String("NOT MADE YET")
                   : r.current  ? juce::String("IN USE ") +
                                     (shown.rate == vis::Rate::half ? "X1/2" : shown.rate == vis::Rate::two ? "X2" : "X1")
                                : juce::String("DEFAULT");
        rows.push_back(r);
    }
    for (const auto& p : control_.loaded()) {
        VisPickerComponent::Row r;
        r.name = juce::File(str(p)).getFileName().toUpperCase();
        r.current = shown.slot < 0 && shown.path == p;
        r.detail = r.current && gif_ != nullptr ? juce::String(static_cast<int>(gif_->count())) + " FR" : juce::String("LOADED");
        rows.push_back(r);
    }
    VisPickerComponent::Row load;
    load.name = "LOAD GIF...";
    load.detail = "16 MB MAX";
    load.load = true;
    rows.push_back(load);
    picker_.set_rows(rows);
    const auto r = vis::picker_rect(strip_.layout()[vis::VisPart::gif], rows.size(),
                                    window_.isEmpty() ? 1080 : window_.getHeight());
    picker_.setBounds(to_juce(r));
}

void VisualsController::update_strip(double)
{
    if (!strip_open_) {
        return;
    }
    VisStripComponent::Look look;
    look.shown = control_.shown();
    look.pending = control_.pending().has_value();
    look.picker_open = picker_open_;
    look.right = strip_right_;
    look.gif_name = gif_name(look.shown);
    if (loading_) {
        look.gif_detail = "DECODING";
    } else if (look.pending) {
        look.gif_detail = "ON THE NEXT BAR";
    } else if (gif_ == nullptr) {
        look.gif_detail = "NO GIF";
    } else {
        look.gif_detail = juce::String(static_cast<int>(gif_->count())) + " FR";
        if (divisor_ > 1) {
            look.gif_detail << juce::String::fromUTF8(" \xc2\xb7 GIF SLOWED");
        }
    }
    look.learn = learn_ != nullptr && learn_->on();
    if (look.learn) {
        look.learn_target = learn_->marked();
        if (mapping_ != nullptr) {
            for (std::size_t i = 0; i < vis::vis_part_count; ++i) {
                if (const auto a = vis::part_action(static_cast<vis::VisPart>(i))) {
                    if (const auto tag = ui::learned_tag(*mapping_, vis::action_name(*a))) {
                        look.tags[i] = str(*tag);
                    }
                }
            }
        }
    }
    strip_.set_look(look);
}

void VisualsController::strip_part(vis::VisPart part, int x)
{
    using P = vis::VisPart;
    if (learn_ != nullptr && learn_->on()) {
        if (const auto a = vis::part_action(part)) {
            learn_->select(vis::action_name(*a)); // the next MIDI control binds to it
        } else if (part == P::done) {
            open_strip(false);
        }
        update_strip(now_ms_);
        return;
    }
    switch (part) {
    case P::gif: open_picker(!picker_open_); return;
    case P::done: open_strip(false); return;
    case P::intensity:
        perform({vis::VisAction::Kind::intensity, vis::intensity_at(strip_.layout(), x)}, true, 0.0f, now_ms());
        return;
    default: break;
    }
    if (const auto a = vis::part_action(part)) {
        perform(*a, true, 0.0f, now_ms());
    }
}

void VisualsController::perform(const vis::VisAction& action, bool pressed, float value, double when)
{
    if (action.kind == vis::VisAction::Kind::strip) {
        if (pressed) {
            open_strip(!strip_open_);
        }
        return;
    }
    const bool was_on = control_.settings().on;
    if (control_.apply(action, pressed, value, when, model_.state().transport.playing)) {
        settings_dirty_ = true;
        settings_changed_ms_ = now_ms_;
        if (control_.settings().on != was_on && on_layout_changed) {
            on_layout_changed(); // OFF: the column takes the width (0076)
        }
    }
    if (picker_open_) {
        update_picker();
    }
    update_strip(now_ms_);
}

void VisualsController::load_file(const juce::File& file)
{
    if (file.getSize() > static_cast<juce::int64>(ui::gif::max_file_bytes)) {
        if (post_message) {
            post_message(str(ui::gif::error_message(ui::gif::Error::too_big)), ui::MessageKind::failure);
        }
        return;
    }
    const auto path = file.getFullPathName().toStdString();
    control_.add_loaded(path);
    if (control_.pick({-1, path}, model_.state().transport.playing)) {
        settings_dirty_ = true;
        settings_changed_ms_ = now_ms_;
    }
    if (picker_open_) {
        update_picker();
    }
    update_strip(now_ms_);
}

void VisualsController::start_load(const GifKey& key)
{
    loading_ = true;
    loading_key_ = key;
    load_id_ = loader_.load(key.slot, key.slot < 0 ? juce::File(str(key.path)) : juce::File());
}

void VisualsController::poll_loader()
{
    while (auto done = loader_.poll()) {
        if (done->id != load_id_) {
            continue; // superseded
        }
        loading_ = false;
        const GifKey key = loading_key_;
        loading_key_ = {};
        if (done->frames != nullptr) {
            if (key == key_of(control_.settings())) {
                gif_ = done->frames; // shown now
                gif_key_ = key;
                divisor_bpm_ = 0.0;  // recompute GIF SLOWED
                clock_.reset();
            } else {
                next_gif_ = done->frames; // decoded ahead of the bar line
                next_key_ = key;
            }
        } else {
            if (post_message) {
                post_message(str(ui::gif::error_message(done->error)), ui::MessageKind::failure);
            }
            // Refused: the current GIF stays, and the choice goes back to it
            // (GIF 01 when there is none).
            const GifKey back = gif_ != nullptr ? gif_key_ : GifKey{0, {}};
            auto s = control_.settings();
            if (key_of(s) == key && !(key == back)) {
                s.slot = back.slot;
                s.path = back.path;
                control_.set(s);
                settings_dirty_ = true;
                settings_changed_ms_ = now_ms_;
            } else if (control_.pending() && key_of(*control_.pending()) == key) {
                control_.set(control_.settings()); // the waiting change is dropped
            }
            if (gif_ == nullptr) {
                gif_key_ = key; // GIF 01 itself failed: do not try again
            }
        }
        update_strip(now_ms_);
        if (picker_open_) {
            update_picker();
        }
    }
}

void VisualsController::push_words(double now, const ui::KeysView& keys, std::span<const Lane> lanes)
{
    const auto& s = model_.state();
    const auto& t = s.transport;
    const auto lane_of = [&](std::size_t engine) -> const Lane* {
        for (const auto& l : lanes) {
            if (l.engine == engine) {
                return &l;
            }
        }
        return nullptr;
    };
    // In: each new key held.
    for (const auto& chip : keys.chips) {
        const bool before = std::any_of(last_keys_.begin(), last_keys_.end(),
                                        [&](const ui::KeyChip& k) { return k.note == chip.note; });
        if (!before) {
            words_in_.push(vis::key_line(chip.note, keys.velocity > 0 ? keys.velocity : 100, chip.computer));
        }
    }
    last_keys_ = keys.chips;
    // Out: the clips' and arps' notes...
    if (s.notes.count - notes_seen_ > ui::NoteLogView::capacity) {
        notes_seen_ = s.notes.count - ui::NoteLogView::capacity;
    }
    for (; notes_seen_ < s.notes.count; ++notes_seen_) {
        const auto& hit = s.notes.at(notes_seen_);
        const Lane* l = lane_of(hit.track);
        words_out_.push(vis::note_line(l != nullptr ? l->number : hit.track + 1, l != nullptr ? l->name : std::string(),
                                       hit.pitch, hit.velocity));
    }
    // ... and the voices the keys started (tracks with no clip playing).
    std::vector<std::uint16_t> voices;
    for (std::size_t i = 0; i < s.playheads.count && i < s.playheads.shown.size(); ++i) {
        const auto& p = s.playheads.shown[i];
        voices.push_back(p.slot);
        if (std::find(last_voices_.begin(), last_voices_.end(), p.slot) == last_voices_.end() && p.track < ui::max_tracks &&
            !s.tracks[p.track].clip_playing && !p.b) {
            const Lane* l = lane_of(p.track);
            words_out_.push(vis::note_line(l != nullptr ? l->number : p.track + 1, l != nullptr ? l->name : std::string(),
                                           p.note, keys.velocity > 0 ? keys.velocity : 100));
        }
    }
    last_voices_ = std::move(voices);
    // The bar lines, and the live inputs heard in the bar.
    next_bar_word_ = t.playing ? vis::bar_line(t.bar + 1u) : std::string();
    if (t.playing && t.bar != last_bar_ && last_bar_ != ~0u) {
        words_in_.push(vis::bar_line(t.bar));
        words_out_.push(vis::bar_line(t.bar));
        for (const auto& l : lanes) {
            if (l.engine < ui::max_tracks) {
                const float peak = std::max(s.tracks[l.engine].source_peak[0], s.tracks[l.engine].source_peak[1]);
                if (vis::level_fill(peak) > 0.3f) {
                    words_in_.push(vis::input_line(l.number, l.name, peak));
                }
            }
        }
    }
    const double eighth = 60000.0 / std::max(20.0, t.tempo_bpm) / 2.0 * (control_.settings().calm ? 4.0 : 1.0);
    const bool in_changed = words_in_.step(now, eighth);
    const bool out_changed = words_out_.step(now, eighth);
    if (in_changed || out_changed) {
        ++words_revision_;
    }
}

void VisualsController::tick(double now, const ui::KeysView& keys_in, std::span<const Lane> lanes)
{
    ++ticks_;
    now_ms_ = now;
    poll_loader();
    const auto& s = model_.state();
    const auto& t = s.transport;
    const ui::KeysView keys = options_.demo ? vis::demo_keys(*options_.demo, now - demo_t0_) : keys_in;

    // GIF and LOOK changes land on the bar line (or when the transport stops).
    if ((t.playing && last_bar_ != ~0u && t.bar != last_bar_) || (!t.playing && control_.pending())) {
        if (control_.bar()) {
            settings_dirty_ = true;
            settings_changed_ms_ = now;
            update_strip(now);
        }
    }
    push_words(now, keys, lanes);
    if (strip_open_) {
        update_strip(now); // learn mode, its target and tags; repaints only on a change
    }
    last_bar_ = t.playing ? t.bar : ~0u;
    was_playing_ = t.playing;

    // The GIF to show: what the settings say (decoded ahead when it waits for
    // the bar, so the cut lands on it); the demo may say none.
    const bool no_gif = options_.demo && options_.demo->no_gif;
    if (no_gif) {
        gif_.reset();
    } else {
        const GifKey want = key_of(control_.settings());
        const GifKey shown = key_of(control_.shown());
        if (!(want == gif_key_) && want == next_key_ && next_gif_ != nullptr) {
            gif_ = std::move(next_gif_); // the bar line: the decoded-ahead GIF cuts in
            gif_key_ = want;
            next_gif_.reset();
            next_key_ = {};
            divisor_bpm_ = 0.0;
            clock_.reset();
            update_strip(now);
        }
        if (!(want == gif_key_)) {
            if (!(loading_ && loading_key_ == want)) {
                start_load(want);
                update_strip(now);
            }
        } else if (!(shown == gif_key_) && !(shown == next_key_) && !(loading_ && loading_key_ == shown)) {
            start_load(shown);
            update_strip(now);
        }
    }
    if (options_.demo && options_.demo->too_big && ticks_ == 2 && post_message) {
        post_message(str(ui::gif::error_message(ui::gif::Error::too_big)), ui::MessageKind::failure);
    }

    // Settings are written a second after the last change.
    if (settings_dirty_ && now - settings_changed_ms_ > 1000.0) {
        save_settings();
    }

    // The GPU budget (0076): timed draws in, the update rate out.
    if (const auto samples = renderer_.gpu_samples(); samples != gpu_seen_) {
        gpu_seen_ = samples;
        budget_.report(renderer_.gpu_ms(), now);
    }
    const bool paused = budget_.level() == vis::GpuBudget::Level::frozen;
    if (paused != paused_) {
        paused_ = paused;
        if (on_paused) {
            on_paused(paused);
        }
    }

    const bool on = control_.settings().on;
    const juce::String note = !on && fullscreen_ ? juce::String::fromUTF8("VISUALS OFF \xc2\xb7 VIS STRIP: HOLD VIS")
                              : gif_ == nullptr && !loading_ ? juce::String("NO GIF")
                                                             : juce::String();
    left_.set_note(note);
    right_.set_note(note);
    full_.set_note(note);
    left_.set_words(words_in_.lines(), on, next_bar_word_);
    right_.set_words(words_out_.lines(), on, next_bar_word_);
    full_.set_words(words_in_.lines(), on, next_bar_word_); // full-screen: only the left one (0076)

    const bool visible = fullscreen_ || !left_area_.isEmpty();
    if (!visible || !on) {
        VisualsRenderer::Scene empty;
        if (!(empty == last_scene_)) {
            last_scene_ = empty;
            renderer_.set_scene(empty);
            left_.set_picture(nullptr, 0, 0, {});
            right_.set_picture(nullptr, 0, 0, {});
            full_.set_picture(nullptr, 0, 0, {});
            if (request_gl_repaint) {
                request_gl_repaint();
            }
        }
        return;
    }
    if (!budget_.due(now)) {
        return; // the budget's rate, or frozen: the picture holds
    }

    // The masks.
    std::vector<std::size_t> engines;
    std::vector<std::uint8_t> colours;
    for (const auto& l : lanes) {
        engines.push_back(l.engine);
        colours.push_back(l.colour);
    }
    vis::FeedInput in;
    in.state = &s;
    in.lanes = engines;
    in.lane_colours = colours;
    in.keys = keys.chips;
    in.velocity = keys.velocity > 0 ? keys.velocity : 100;
    in.now_ms = now;
    in.calm = control_.settings().calm;
    feed_.update(in);

    const auto& set = control_.settings();
    const int gw = gif_ != nullptr ? gif_->width : 1;
    const int gh = gif_ != nullptr ? gif_->height : 1;
    // GIF SLOWED (NO STROBE): recomputed when the GIF, the tempo or the rate changes.
    const double fps = vis::frames_per_second(t.tempo_bpm, set.rate, set.calm);
    if (gif_ != nullptr && std::abs(fps - divisor_bpm_) > 1e-6) {
        divisor_bpm_ = fps;
        const int d = options_.demo && options_.demo->slowed ? 4 : vis::slow_divisor(gif_->flash, fps);
        if (d > 1 && d != divisor_ && post_message) {
            post_message("GIF SLOWED", ui::MessageKind::info);
        }
        divisor_ = d;
        update_strip(now);
    }
    const std::size_t frames = gif_ != nullptr ? gif_->count() : 0;
    const std::size_t frame = clock_.frame(t.playing, t.song_beats, set.rate, set.calm, divisor_, frames);
    const std::size_t prev = frames > 0 ? (frame + frames - 1) % frames : 0;

    const auto guard = [&](vis::Mask m, vis::StrobeGuard& g, int h) {
        const float wanted = vis::lit_fraction(m, h);
        const float allowed = g.admit(wanted, now);
        if (wanted > 0.0f && allowed < wanted - 1e-4f) {
            m = vis::scaled(m, allowed / wanted);
        }
        return m;
    };
    const auto area = [&](const juce::Rectangle<int>& r, const juce::Rectangle<int>& cover_target, const vis::Mask& m,
                          vis::Anchor anchor) {
        vis::Area a;
        a.area = to_rect(r);
        a.image = vis::cover(gw, gh, to_rect(cover_target), anchor);
        a.mask = m;
        a.look = set.look;
        a.colour = set.colour;
        a.block = vis::block_size(fullscreen_ ? r.getWidth() / 2 : r.getWidth());
        a.shift = static_cast<int>(feed_.hits() & 1u);
        a.brightness = vis::brightness(set, fullscreen_);
        return a;
    };
    VisualsRenderer::Scene scene;
    scene.gif = gif_;
    scene.frame = frame;
    scene.prev = prev;
    if (fullscreen_) {
        // One picture across the screen: the left half masked by L, the
        // right half by R, with no seam (0076, 0201).
        const auto w = window_;
        const auto halves = vis::fullscreen_halves(to_rect(w));
        const auto lh = to_juce(halves.left);
        const auto rh = to_juce(halves.right);
        scene.areas.push_back(area(lh, w, guard(feed_.left(), strobe_in_, w.getHeight()), vis::Anchor::centre));
        scene.areas.push_back(area(rh, w, guard(feed_.right(), strobe_out_, w.getHeight()), vis::Anchor::centre));
        scene.areas[0].block = scene.areas[1].block = vis::block_size(w.getWidth() / 4);
    } else {
        // The side columns anchor outward: L shows the picture's left edge,
        // R its right edge (0154).
        scene.areas.push_back(area(left_area_, left_area_, guard(feed_.left(), strobe_in_, left_area_.getHeight()),
                                   vis::Anchor::left));
        scene.areas.push_back(area(right_area_, right_area_, guard(feed_.right(), strobe_out_, right_area_.getHeight()),
                                   vis::Anchor::right));
    }
    if (scene == last_scene_) {
        return;
    }
    last_scene_ = scene;
    ++updates_;
    renderer_.set_scene(scene);
    if (fullscreen_) {
        full_.set_picture(gif_, frame, prev, scene.areas);
    } else {
        left_.set_picture(gif_, frame, prev, {scene.areas[0]});
        right_.set_picture(gif_, frame, prev, {scene.areas[1]});
    }
    if (request_gl_repaint) {
        request_gl_repaint();
    }
}

juce::String VisualsController::stats() const
{
    juce::String s;
    s << "visuals " << (control_.settings().on ? "on" : "off") << ", " << static_cast<juce::int64>(updates_)
      << " picture updates in " << static_cast<juce::int64>(ticks_) << " ticks, budget level "
      << static_cast<int>(budget_.level()) << ", GPU ";
    if (renderer_.gpu_ms() >= 0.0) {
        s << juce::String(renderer_.gpu_ms(), 3) << " ms (last of " << static_cast<juce::int64>(renderer_.gpu_samples())
          << " timed draws)";
    } else {
        s << "not timed";
    }
    if (gif_ != nullptr) {
        s << ", GIF " << gif_->width << "x" << gif_->height << " " << static_cast<int>(gif_->count()) << " frames ("
          << static_cast<int>(renderer_.uploaded_frames()) << " on the GPU), divisor " << divisor_;
    } else {
        s << ", no GIF";
    }
    s << ", " << renderer_.info();
    return s;
}

} // namespace pun::app
