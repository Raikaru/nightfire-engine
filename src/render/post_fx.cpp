#include "render/post_fx.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nf {

using namespace gl;

namespace {

// One triangle covering the viewport; v_uv runs 0..1 across it.
const char* kVertex = R"(#version 330 core
out vec2 v_uv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Scene -> half resolution, keeping only what exceeds the threshold (soft knee below it).
const char* kPrefilter = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec2 u_texel;       // of the source
uniform float u_threshold;
out vec4 o_color;
void main() {
    vec3 c = texture(u_tex, v_uv + u_texel * vec2(-1.0, -1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, -1.0)).rgb +
             texture(u_tex, v_uv + u_texel * vec2(-1.0, 1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, 1.0)).rgb;
    c = clamp(c * 0.25, 0.0, 8.0);
    float brightness = max(c.r, max(c.g, c.b));
    float knee = 0.25 * u_threshold;
    float soft = clamp(brightness - u_threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-4);
    o_color = vec4(c * max(soft, brightness - u_threshold) / max(brightness, 1e-4), 1.0);
}
)";

const char* kDown = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec2 u_texel;
out vec4 o_color;
void main() {
    vec3 c = texture(u_tex, v_uv).rgb * 4.0;
    c += texture(u_tex, v_uv + u_texel * vec2(-1.0, -1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, -1.0)).rgb;
    c += texture(u_tex, v_uv + u_texel * vec2(-1.0, 1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, 1.0)).rgb;
    o_color = vec4(c / 8.0, 1.0);
}
)";

// 3x3 tent, blended additively onto the next larger level.
const char* kUp = R"(#version 330 core
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec2 u_texel;
out vec4 o_color;
void main() {
    vec3 c = texture(u_tex, v_uv).rgb * 4.0;
    c += (texture(u_tex, v_uv + u_texel * vec2(-1.0, 0.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, 0.0)).rgb +
          texture(u_tex, v_uv + u_texel * vec2(0.0, -1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(0.0, 1.0)).rgb) * 2.0;
    c += texture(u_tex, v_uv + u_texel * vec2(-1.0, -1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, -1.0)).rgb +
         texture(u_tex, v_uv + u_texel * vec2(-1.0, 1.0)).rgb + texture(u_tex, v_uv + u_texel * vec2(1.0, 1.0)).rgb;
    o_color = vec4(c / 16.0, 1.0);
}
)";

// Scene + bloom -> display. Identity up to u_shoulder, exponential roll-off to 1.0 above it (slope 1 at the
// join), and a half-LSB ordered noise so the smooth gradients do not band in 8 bits.
const char* kComposite = R"(#version 330 core
uniform sampler2D u_scene;
uniform sampler2D u_bloom;
uniform vec2 u_size;
uniform float u_bloom_strength;
uniform float u_exposure;
uniform float u_shoulder;
out vec4 o_color;
void main() {
    vec2 uv = gl_FragCoord.xy / u_size;
    vec3 c = max(texture(u_scene, uv).rgb, 0.0);
    c += texture(u_bloom, uv).rgb * u_bloom_strength;
    c *= u_exposure;
    float range = 1.0 - u_shoulder;
    c = min(c, u_shoulder) + range * (1.0 - exp(-max(c - u_shoulder, 0.0) / range));
    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    o_color = vec4(c + (noise - 0.5) / 255.0, 1.0);
}
)";

// Scalable ambient obscurance (McGuire et al.): view-space positions and normals are rebuilt from depth,
// a rotated spiral of taps inside the projected radius accumulates how much nearby geometry rises above
// the tangent plane.
const char* kAo = R"(#version 330 core
uniform sampler2D u_depth;
uniform vec2 u_size;        // target size in pixels
uniform vec4 u_rect;        // view rectangle: x, y, w, h
uniform vec4 u_proj;        // tan(fovx / 2), tan(fovy / 2), near, far
uniform float u_radius;
uniform vec2 u_fade;
uniform int u_sphere_count;
uniform vec4 u_spheres[32];   // view space: xyz centre, w radius
out vec4 o_color;
float view_z(float d) {
    float n = u_proj.z, f = u_proj.w;
    return 2.0 * n * f / (f + n - (d * 2.0 - 1.0) * (f - n));
}
vec3 view_pos(vec2 px) {
    px = clamp(px, u_rect.xy + 0.5, u_rect.xy + u_rect.zw - 0.5);
    float z = view_z(texture(u_depth, px / u_size).r);
    vec2 ndc = (px - u_rect.xy) / u_rect.zw * 2.0 - 1.0;
    return vec3(ndc * u_proj.xy * z, -z);
}
void main() {
    vec2 px = gl_FragCoord.xy;
    if (texture(u_depth, px / u_size).r >= 1.0) { o_color = vec4(1.0); return; }
    vec3 p = view_pos(px);
    float z = -p.z;
    float radius_px = u_radius * u_rect.w / (2.0 * u_proj.y * z);
    if (z >= u_fade.y || radius_px < 1.5) { o_color = vec4(1.0); return; }
    radius_px = min(radius_px, 0.12 * u_rect.w);

    vec3 right = view_pos(px + vec2(1.0, 0.0)) - p, left = p - view_pos(px - vec2(1.0, 0.0));
    vec3 up = view_pos(px + vec2(0.0, 1.0)) - p, down = p - view_pos(px - vec2(0.0, 1.0));
    vec3 n = normalize(cross(abs(right.z) < abs(left.z) ? right : left, abs(up.z) < abs(down.z) ? up : down));

    const int kTaps = 12;
    float phi = 6.2831853 * fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715))));
    float r2 = u_radius * u_radius, bias = 0.012 + 0.002 * z, sum = 0.0;
    for (int i = 0; i < kTaps; ++i) {
        float t = (float(i) + 0.5) / float(kTaps);
        float a = phi + t * 6.2831853 * 5.0;
        vec3 v = view_pos(px + vec2(cos(a), sin(a)) * (radius_px * t)) - p;
        float vv = dot(v, v), f = max(r2 - vv, 0.0);
        sum += f * f * f * max(dot(v, n) - bias, 0.0) / (vv + 0.0001);
    }
    float ao = max(0.0, 1.0 - sum * 5.0 / (r2 * r2 * r2 * float(kTaps)));
    // Character stand-ins: a sphere of radius r at distance l in direction d occludes cos(n, d) * (r / l)^2
    // of the hemisphere (Quilez), which is a soft blob directly beneath it fading with height.
    float blocked = 0.0;
    for (int i = 0; i < u_sphere_count; ++i) {
        vec3 d = u_spheres[i].xyz - p;
        float l2 = dot(d, d), r = u_spheres[i].w;
        if (l2 > 25.0 * r * r) continue;
        blocked += max(dot(n, d) * inversesqrt(l2), 0.0) * min(r * r / l2, 1.0) * (1.0 - l2 / (25.0 * r * r));
    }
    ao *= 1.0 - min(0.8 * blocked, 0.7);
    o_color = vec4(mix(ao, 1.0, smoothstep(u_fade.x, u_fade.y, z)));
}
)";

// Separable depth-aware blur: removes the per-pixel rotation noise without bleeding across edges.
const char* kAoBlur = R"(#version 330 core
uniform sampler2D u_ao;
uniform sampler2D u_depth;
uniform vec2 u_size;
uniform vec4 u_rect;
uniform vec4 u_proj;
uniform vec2 u_axis;
out vec4 o_color;
float view_z(vec2 px) {
    float n = u_proj.z, f = u_proj.w;
    return 2.0 * n * f / (f + n - (texture(u_depth, px / u_size).r * 2.0 - 1.0) * (f - n));
}
void main() {
    vec2 px = gl_FragCoord.xy;
    float z = view_z(px), sum = 0.0, weight = 0.0;
    for (int i = -3; i <= 3; ++i) {
        vec2 q = clamp(px + u_axis * float(i), u_rect.xy + 0.5, u_rect.xy + u_rect.zw - 0.5);
        float w = (4.0 - abs(float(i))) * max(0.0, 1.0 - abs(view_z(q) - z) / (0.03 * z + 0.02));
        sum += texture(u_ao, q / u_size).r * w;
        weight += w;
    }
    o_color = vec4(weight > 0.0 ? sum / weight : texture(u_ao, px / u_size).r);
}
)";

const char* kAoApply = R"(#version 330 core
uniform sampler2D u_ao;
uniform vec2 u_size;
uniform float u_strength;
out vec4 o_color;
void main() {
    o_color = vec4(vec3(mix(1.0, texture(u_ao, gl_FragCoord.xy / u_size).r, u_strength)), 1.0);
}
)";

// FXAA (Lottes), the compact console variant: finds the local edge direction from four diagonal lumas and
// blends along it. Runs on the tone-mapped image, where bright edges no longer dominate the average.
const char* kFxaa = R"(#version 330 core
uniform sampler2D u_tex;
uniform vec2 u_size;
uniform vec4 u_rect;
out vec4 o_color;
vec3 tap(vec2 px) {
    return texture(u_tex, clamp(px, u_rect.xy + 0.5, u_rect.xy + u_rect.zw - 0.5) / u_size).rgb;
}
void main() {
    const vec3 kLuma = vec3(0.299, 0.587, 0.114);
    vec2 px = gl_FragCoord.xy;
    vec3 m = tap(px);
    float nw = dot(tap(px + vec2(-1.0, 1.0)), kLuma), ne = dot(tap(px + vec2(1.0, 1.0)), kLuma);
    float sw = dot(tap(px + vec2(-1.0, -1.0)), kLuma), se = dot(tap(px + vec2(1.0, -1.0)), kLuma);
    float lm = dot(m, kLuma);
    float lo = min(lm, min(min(nw, ne), min(sw, se))), hi = max(lm, max(max(nw, ne), max(sw, se)));
    if (hi - lo < max(0.04, hi * 0.125)) { o_color = vec4(m, 1.0); return; }   // flat area: leave texture detail alone
    vec2 dir = vec2(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
    float reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + reduce), -8.0, 8.0);
    vec3 a = 0.5 * (tap(px + dir * (1.0 / 3.0 - 0.5)) + tap(px + dir * (2.0 / 3.0 - 0.5)));
    vec3 b = a * 0.5 + 0.25 * (tap(px - dir * 0.5) + tap(px + dir * 0.5));
    float lb = dot(b, kLuma);
    o_color = vec4(lb < lo || lb > hi ? a : b, 1.0);
}
)";

void set_sampler(GLuint program, const char* name, int unit) {
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, name), unit);
}

GLint loc(GLuint program, const char* name) { return glGetUniformLocation(program, name); }

void bind(int unit, GLuint texture) {
    glActiveTexture(GLenum(GL_TEXTURE0 + unit));
    glBindTexture(GL_TEXTURE_2D, texture);
}

}  // namespace

PostFx::PostFx(int msaa_samples) : samples_(std::max(0, msaa_samples)) {
    glGenVertexArrays(1, &vao_);
    prefilter_ = compile_program(kVertex, kPrefilter);
    down_ = compile_program(kVertex, kDown);
    up_ = compile_program(kVertex, kUp);
    composite_ = compile_program(kVertex, kComposite);
    ao_program_ = compile_program(kVertex, kAo);
    ao_blur_program_ = compile_program(kVertex, kAoBlur);
    ao_apply_ = compile_program(kVertex, kAoApply);
    fxaa_ = compile_program(kVertex, kFxaa);
    set_sampler(fxaa_, "u_tex", 0);
    set_sampler(prefilter_, "u_tex", 0);
    set_sampler(down_, "u_tex", 0);
    set_sampler(up_, "u_tex", 0);
    set_sampler(composite_, "u_scene", 0);
    set_sampler(composite_, "u_bloom", 1);
    set_sampler(ao_program_, "u_depth", 0);
    set_sampler(ao_blur_program_, "u_ao", 0);
    set_sampler(ao_blur_program_, "u_depth", 1);
    set_sampler(ao_apply_, "u_ao", 0);
    glUseProgram(0);
}

PostFx::~PostFx() {
    release();
    for (GLuint p : {prefilter_, down_, up_, composite_, ao_program_, ao_blur_program_, ao_apply_, fxaa_}) glDeleteProgram(p);
    glDeleteVertexArrays(1, &vao_);
}

PostFx::Target PostFx::make_target(int w, int h, GLint internal_format, GLenum format, GLenum type) {
    Target t;
    t.w = w;
    t.h = h;
    const bool depth = format == GL_DEPTH_COMPONENT;
    glGenTextures(1, &t.texture);
    glBindTexture(GL_TEXTURE_2D, t.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, w, h, 0, format, type, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, depth ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, depth ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &t.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, depth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
    if (depth) {
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
    }
    return t;
}

void PostFx::release() {
    auto drop = [](Target& t) {
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
        if (t.texture) glDeleteTextures(1, &t.texture);
        t = {};
    };
    if (samples_ > 0 && scene_fbo_) glDeleteFramebuffers(1, &scene_fbo_);
    if (scene_color_rb_) glDeleteRenderbuffers(1, &scene_color_rb_);
    if (scene_depth_rb_) glDeleteRenderbuffers(1, &scene_depth_rb_);
    if (resolve_depth_) glDeleteTextures(1, &resolve_depth_);
    scene_fbo_ = scene_color_rb_ = scene_depth_rb_ = resolve_depth_ = 0;
    drop(resolve_);
    drop(depth_copy_);
    drop(ao_);
    drop(ao_blur_);
    drop(ldr_);
    for (Target& t : bloom_) drop(t);
    bloom_.clear();
}

void PostFx::resize(int width, int height) {
    release();
    width_ = width;
    height_ = height;
    resolve_ = make_target(width, height, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT);
    if (samples_ > 0) {
        glGenFramebuffers(1, &scene_fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_);
        glGenRenderbuffers(1, &scene_color_rb_);
        glBindRenderbuffer(GL_RENDERBUFFER, scene_color_rb_);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples_, GL_RGBA16F, width, height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, scene_color_rb_);
        glGenRenderbuffers(1, &scene_depth_rb_);
        glBindRenderbuffer(GL_RENDERBUFFER, scene_depth_rb_);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples_, GL_DEPTH_COMPONENT24, width, height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, scene_depth_rb_);
    } else {
        scene_fbo_ = resolve_.fbo;
        glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_);
        glGenTextures(1, &resolve_depth_);
        glBindTexture(GL_TEXTURE_2D, resolve_depth_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, width, height, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, resolve_depth_, 0);
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        std::fprintf(stderr, "post fx: scene framebuffer incomplete (%dx%d, %d samples)\n", width, height, samples_);
    depth_copy_ = make_target(width, height, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
    ao_ = make_target(width, height, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
    ao_blur_ = make_target(width, height, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
    ldr_ = make_target(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    for (int w = width / 2, h = height / 2; bloom_.size() < 6 && std::min(w, h) >= 8; w /= 2, h /= 2)
        bloom_.push_back(make_target(w, h, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT));
}

PostFx::Saved PostFx::save_state() const {
    Saved s;
    s.scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_SCISSOR_BOX, s.box);
    glGetIntegerv(GL_VIEWPORT, s.viewport);
    return s;
}

void PostFx::restore_state(const Saved& s) const {
    if (s.scissor) glEnable(GL_SCISSOR_TEST);
    else glDisable(GL_SCISSOR_TEST);
    glScissor(s.box[0], s.box[1], s.box[2], s.box[3]);
    glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
}

void PostFx::begin(int width, int height) {
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &output_fbo_);
    if (width != width_ || height != height_ || !scene_fbo_) resize(std::max(1, width), std::max(1, height));
    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void PostFx::ambient_occlusion(const Rect& view, float fovy, float near_plane, float far_plane,
                               std::span<const std::array<float, 4>> occluders) {
    if (!settings.ambient_occlusion || !scene_fbo_ || view.w <= 0 || view.h <= 0) return;
    const Saved saved = save_state();
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);  // the depth blit honours the write mask

    glBindFramebuffer(GL_READ_FRAMEBUFFER, scene_fbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, depth_copy_.fbo);
    glBlitFramebuffer(view.x, view.y, view.x + view.w, view.y + view.h, view.x, view.y, view.x + view.w,
                      view.y + view.h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glDepthMask(GL_FALSE);

    const float tan_y = std::tan(fovy * 0.5f), tan_x = tan_y * float(view.w) / float(view.h);
    auto common = [&](GLuint program) {
        glUseProgram(program);
        glUniform2f(loc(program, "u_size"), float(width_), float(height_));
        glUniform4f(loc(program, "u_rect"), float(view.x), float(view.y), float(view.w), float(view.h));
        glUniform4f(loc(program, "u_proj"), tan_x, tan_y, near_plane, far_plane);
    };
    glBindVertexArray(vao_);
    glViewport(view.x, view.y, view.w, view.h);

    glBindFramebuffer(GL_FRAMEBUFFER, ao_.fbo);
    common(ao_program_);
    glUniform1f(loc(ao_program_, "u_radius"), settings.ao_radius);
    glUniform2f(loc(ao_program_, "u_fade"), settings.ao_fade_start, settings.ao_fade_end);
    const std::size_t spheres = std::min(occluders.size(), kMaxOccluders);
    glUniform1i(loc(ao_program_, "u_sphere_count"), int(spheres));
    if (spheres > 0) glUniform4fv(loc(ao_program_, "u_spheres[0]"), GLsizei(spheres), occluders[0].data());
    bind(0, depth_copy_.texture);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    common(ao_blur_program_);
    bind(1, depth_copy_.texture);
    glBindFramebuffer(GL_FRAMEBUFFER, ao_blur_.fbo);
    glUniform2f(loc(ao_blur_program_, "u_axis"), 1, 0);
    bind(0, ao_.texture);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, ao_.fbo);
    glUniform2f(loc(ao_blur_program_, "u_axis"), 0, 1);
    bind(0, ao_blur_.texture);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_);
    glUseProgram(ao_apply_);
    glUniform2f(loc(ao_apply_, "u_size"), float(width_), float(height_));
    glUniform1f(loc(ao_apply_, "u_strength"), settings.ao_strength);
    bind(0, ao_.texture);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    bind(1, 0);
    bind(0, 0);
    restore_state(saved);
}

void PostFx::end(const Rect& view) {
    if (!scene_fbo_) return;
    const Saved saved = save_state();
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);

    if (samples_ > 0) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, scene_fbo_);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_.fbo);
        glBlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    glBindVertexArray(vao_);
    const bool bloom = settings.bloom && !bloom_.empty();
    if (bloom) {
        auto pass = [&](GLuint program, const Target& dst, GLuint src_texture, int src_w, int src_h) {
            glBindFramebuffer(GL_FRAMEBUFFER, dst.fbo);
            glViewport(0, 0, dst.w, dst.h);
            glUseProgram(program);
            glUniform2f(loc(program, "u_texel"), 1.0f / float(src_w), 1.0f / float(src_h));
            bind(0, src_texture);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        };
        glUseProgram(prefilter_);
        glUniform1f(loc(prefilter_, "u_threshold"), settings.bloom_threshold);
        pass(prefilter_, bloom_[0], resolve_.texture, width_, height_);
        for (std::size_t i = 1; i < bloom_.size(); ++i)
            pass(down_, bloom_[i], bloom_[i - 1].texture, bloom_[i - 1].w, bloom_[i - 1].h);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
        for (std::size_t i = bloom_.size() - 1; i > 0; --i)
            pass(up_, bloom_[i - 1], bloom_[i].texture, bloom_[i].w, bloom_[i].h);
        glDisable(GL_BLEND);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, settings.fxaa ? ldr_.fbo : GLuint(output_fbo_));
    glViewport(view.x, view.y, view.w, view.h);
    glUseProgram(composite_);
    glUniform2f(loc(composite_, "u_size"), float(width_), float(height_));
    glUniform1f(loc(composite_, "u_bloom_strength"),
                bloom ? settings.bloom_strength / float(bloom_.size()) : 0.0f);
    glUniform1f(loc(composite_, "u_exposure"), settings.exposure);
    glUniform1f(loc(composite_, "u_shoulder"), std::clamp(settings.shoulder, 0.0f, 0.99f));
    bind(0, resolve_.texture);
    bind(1, bloom ? bloom_[0].texture : resolve_.texture);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    if (settings.fxaa) {
        glBindFramebuffer(GL_FRAMEBUFFER, GLuint(output_fbo_));
        glUseProgram(fxaa_);
        glUniform2f(loc(fxaa_, "u_size"), float(width_), float(height_));
        glUniform4f(loc(fxaa_, "u_rect"), float(view.x), float(view.y), float(view.w), float(view.h));
        bind(0, ldr_.texture);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    bind(1, 0);
    bind(0, 0);
    restore_state(saved);
}

}  // namespace nf
