#include "render/level_renderer.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "assets/collision.hpp"

namespace nf {

using namespace gl;

namespace {

// Override files use the map chunk hash and its local texture index, e.g. 010000fa-43.png.
// `suffix` selects the map: "" the 2x colour override, "-n" a tangent-space normal map (OpenGL green-up),
// "-s" a greyscale specular mask. Material maps may be any size; `width`/`height` return what was loaded.
std::vector<std::uint8_t> load_texture_override(const std::filesystem::path& dir, std::uint32_t chunk_hash,
                                                std::int32_t index, const Texture& stock, const char* suffix,
                                                int& width, int& height) {
    if (dir.empty() || stock.frames != 1) return {};
    const bool colour = !*suffix;
    char filename[40];
    std::snprintf(filename, sizeof(filename), "%08x-%d%s.png", chunk_hash, index, suffix);
    const auto path = dir / filename;
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        if (error) SDL_Log("Texture override %s: %s", path.string().c_str(), error.message().c_str());
        return {};
    }

    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    Surface png(SDL_LoadPNG(path.string().c_str()), SDL_DestroySurface);
    if (!png) {
        SDL_Log("Texture override %s: %s", path.string().c_str(), SDL_GetError());
        return {};
    }
    if (colour && (png->w != int(stock.width * 2) || png->h != int(stock.height * 2))) {
        SDL_Log("Texture override %s: expected %ux%u", path.string().c_str(), stock.width * 2, stock.height * 2);
        return {};
    }
    Surface rgba(SDL_ConvertSurface(png.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    // PNGs are top-row-first. The map renderer uploads the bottom row first.
    if (!rgba || !SDL_FlipSurface(rgba.get(), SDL_FLIP_VERTICAL)) {
        SDL_Log("Texture override %s: %s", path.string().c_str(), SDL_GetError());
        return {};
    }
    const std::size_t row_bytes = std::size_t(rgba->w) * 4;
    std::vector<std::uint8_t> pixels(row_bytes * rgba->h);
    for (int y = 0; y < rgba->h; ++y)
        SDL_memcpy(pixels.data() + y * row_bytes, static_cast<const std::uint8_t*>(rgba->pixels) + y * rgba->pitch, row_bytes);
    SDL_Log("Texture override loaded: %s (%dx%d)", path.string().c_str(), rgba->w, rgba->h);
    width = rgba->w;
    height = rgba->h;
    return pixels;
}

// Surface detail without authored maps: treats the texture's luminance as height (Sobel, wrapping) for the
// normal, and uses brightness as the specular mask (alpha), so painted grooves and grain catch the light.
std::vector<std::uint8_t> generate_normal_map(const std::uint8_t* rgba, int w, int h) {
    std::vector<float> height(std::size_t(w) * h);
    for (std::size_t i = 0; i < height.size(); ++i)
        height[i] = (0.299f * rgba[i * 4] + 0.587f * rgba[i * 4 + 1] + 0.114f * rgba[i * 4 + 2]) / 255.0f;
    auto at = [&](int x, int y) { return height[std::size_t((y + h) % h) * w + std::size_t((x + w) % w)]; };
    std::vector<std::uint8_t> out(height.size() * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float sx = at(x + 1, y - 1) + 2 * at(x + 1, y) + at(x + 1, y + 1) - at(x - 1, y - 1) - 2 * at(x - 1, y) - at(x - 1, y + 1);
            const float sy = at(x - 1, y + 1) + 2 * at(x, y + 1) + at(x + 1, y + 1) - at(x - 1, y - 1) - 2 * at(x, y - 1) - at(x + 1, y - 1);
            float n[3] = {-sx * 0.75f, -sy * 0.75f, 1.0f};
            const float inv = 1.0f / std::sqrt(n[0] * n[0] + n[1] * n[1] + 1.0f);
            std::uint8_t* o = &out[(std::size_t(y) * w + x) * 4];
            for (int k = 0; k < 3; ++k) o[k] = std::uint8_t(std::lround((n[k] * inv * 0.5f + 0.5f) * 255.0f));
            o[3] = std::uint8_t(std::lround(std::clamp(at(x, y) * 1.3f - 0.15f, 0.0f, 1.0f) * 255.0f));
        }
    }
    return out;
}

// Vertex colour: the GS modulates (TFX = MODULATE, TCC = 1) as Cs = Ct * Cf >> 7 with 0x80 = 1.0 per
// channel, and the VIF colour stream reaches it unscaled (the EE draw path uploads matrices and DMA
// chains only). File bytes run 0x00..0xFF with fully-lit surfaces clamped at 0xFF (~2x, usually harmless
// on mid-tone textures; hot on bright texels such as foliage) — matched-surface PCSX2 comparisons show
// a uniform ~2.2x ratio versus byte/255 rendering, confirming the wire scale. Alpha stays in GS units.
const char* kVertexShader = R"(#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_rgba;
layout(location = 3) in vec3 a_normal;
uniform mat4 u_mvp;
uniform mat4 u_model;
uniform vec3 u_tint;
out vec2 v_uv;
out vec3 v_world;
out vec3 v_normal;
out vec3 v_color;
out float v_alpha;
out float v_depth;
void main() {
    v_uv = a_uv;
    v_color = a_rgba.rgb * (255.0 / 128.0) * u_tint;
    v_alpha = floor(a_rgba.a * 255.0 + 0.5);
    gl_Position = u_mvp * vec4(a_pos, 1.0);
    v_depth = gl_Position.w;
    v_world = (u_model * vec4(a_pos, 1.0)).xyz;
    v_normal = mat3(u_model) * a_normal;
}
)";

// u_atest: -1 = alpha test off, else the GS ATST method (0 never .. 7 notequal) against u_aref.
// The texture decoder stores alpha as min(255, 2 * a), so the GS texel alpha is recovered with * 127.5.
const char* kFragmentShader = R"(#version 330 core
in vec2 v_uv;
in vec3 v_color;
in float v_alpha;
in float v_depth;
in vec3 v_world;
in vec3 v_normal;
uniform sampler2D u_tex;
// Enhanced lighting (not in the original, which only lights characters). No shadows: a light reaches
// every surface inside its radius.
//  - Point lights, added per pixel to the baked vertex colour: xyz = world position, w = radius; colour in
//    vertex-colour units (1.0 = the texture unchanged). col.w = 1: a runtime light (muzzle flash, explosion).
//    col.w = 0: a map radiator, whose light is already baked into the vertex colours, so it only contributes
//    the difference the bumped normal makes plus a highlight.
//  - u_nmap: tangent-space normal in rgb, specular mask in a (generated from the texture, or authored).
//  - u_key: the level's dominant baked light direction (fitted from the vertex colours); shades the bumps of
//    surfaces no point light reaches. w = strength.
uniform sampler2D u_nmap;
uniform float u_bump;       // 0 = surface detail off
uniform vec4 u_key;
uniform int u_light_count;
uniform int u_light_mask;   // bit i clear: light i does not reach this object (a wall is in the way)
uniform vec4 u_light_pos[12];
uniform vec4 u_light_col[12];
uniform vec3 u_eye;
uniform int u_atest;
uniform float u_aref;
uniform int u_cutout;      // 1: alpha-to-coverage batch, o_color.a is the pixel's edge coverage
uniform vec3 u_fog_color;
uniform float u_fog_start;
uniform float u_ceiling;   // 1.0: the GS clamp; large on a float target (RenderOptions::hdr)
out vec4 o_color;
void main() {
    vec4 t = texture(u_tex, v_uv);
    float texel_alpha = floor(t.a * 127.5 + 0.5);
    float a = min(floor(texel_alpha * v_alpha / 128.0), 255.0);
    float coverage = -1.0;
    if (u_cutout != 0) {
        // The texel alpha's half-opaque contour, one pixel wide: MSAA turns it into a smooth edge.
        coverage = clamp((texel_alpha - 64.0) / max(fwidth(texel_alpha), 0.001) + 0.5, 0.0, 1.0);
        if (coverage <= 0.0) discard;
        coverage *= min(v_alpha / 128.0, 1.0);
    } else if (u_atest >= 0) {
        bool pass = false;
        if (u_atest == 1) pass = true;
        else if (u_atest == 2) pass = a < u_aref;
        else if (u_atest == 3) pass = a <= u_aref;
        else if (u_atest == 4) pass = a == u_aref;
        else if (u_atest == 5) pass = a >= u_aref;
        else if (u_atest == 6) pass = a > u_aref;
        else if (u_atest == 7) pass = a != u_aref;
        if (!pass) discard;
    }
    vec3 light = v_color;
    vec3 highlight = vec3(0.0);
    float normal_length = length(v_normal);
    if ((u_light_count > 0 || u_bump > 0.0) && normal_length > 0.001) {
        vec3 view = u_eye - v_world;
        float view_distance = length(view);
        view /= max(view_distance, 1e-4);
        vec3 ng = v_normal / normal_length;
        if (dot(ng, view) < 0.0) ng = -ng;   // nothing is back-face culled: light the side in view
        vec3 n = ng;
        float gloss = 0.0;
        if (u_bump > 0.0) {
            // Cotangent frame from screen-space derivatives: no tangents in the vertex format.
            vec3 dp1 = dFdx(v_world), dp2 = dFdy(v_world);
            vec2 duv1 = dFdx(v_uv), duv2 = dFdy(v_uv);
            vec3 dp2perp = cross(dp2, ng), dp1perp = cross(ng, dp1);
            vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x, bitangent = dp2perp * duv1.y + dp1perp * duv2.y;
            float scale = max(dot(tangent, tangent), dot(bitangent, bitangent));
            if (scale > 1e-20) {
                vec4 m = texture(u_nmap, v_uv);
                vec3 tn = m.xyz * 2.0 - 1.0;
                float fade = u_bump * clamp(1.5 - view_distance / 40.0, 0.0, 1.0);   // flat in the distance
                // World size of one texel: painted backdrops and stretched terrain are far too coarse to carry
                // believable relief, so the effect fades out between 4 and 10 cm per texel.
                vec2 size = vec2(textureSize(u_nmap, 0));
                float texel = sqrt(max(dot(dp1, dp1), dot(dp2, dp2)) /
                                   max(max(dot(duv1 * size, duv1 * size), dot(duv2 * size, duv2 * size)), 1e-12));
                fade *= 1.0 - smoothstep(0.04, 0.1, texel);
                scale = inversesqrt(scale);
                n = normalize(tangent * (scale * tn.x * fade) + bitangent * (scale * tn.y * fade) + ng * max(tn.z, 0.05));
                gloss = m.a * fade;
                // Baked light has no direction of its own: tilt it by how the bump turns towards the key direction.
                float relief = dot(n, u_key.xyz) - dot(ng, u_key.xyz);
                light *= clamp(1.0 + u_key.w * relief, 0.35, 1.9);
                vec3 half_key = normalize(u_key.xyz + view);
                highlight += light * (0.1 * gloss * pow(max(dot(n, half_key), 0.0), 40.0) * max(dot(ng, u_key.xyz), 0.0));
            }
        }
        for (int i = 0; i < u_light_count; ++i) {
            if (((u_light_mask >> i) & 1) == 0) continue;
            vec3 d = u_light_pos[i].xyz - v_world;
            float d2 = dot(d, d), r = u_light_pos[i].w;
            float falloff = clamp(1.0 - d2 / (r * r), 0.0, 1.0);
            falloff *= falloff;
            if (falloff <= 0.0) continue;
            d *= inversesqrt(d2 + 1e-6);
            float diffuse = max(dot(n, d), 0.0);
            // Radiators (w = 0) are baked already: keep only what the bump changes.
            diffuse -= (1.0 - u_light_col[i].w) * max(dot(ng, d), 0.0);
            light += u_light_col[i].rgb * (falloff * diffuse);
            if (gloss > 0.0)
                // Radiators get a faint sheen only: a full highlight glares on bright, rough surfaces.
                highlight += u_light_col[i].rgb * (falloff * gloss * mix(0.08, 0.6, u_light_col[i].w) *
                                                   pow(max(dot(n, normalize(d + view)), 0.0), 32.0));
        }
        light = max(light, 0.0);
    }
    vec3 rgb = clamp(t.rgb * light + highlight * (0.35 + 0.65 * t.rgb), 0.0, u_ceiling);
    if (u_fog_start > 0.0) rgb = mix(u_fog_color, rgb, clamp(u_fog_start / v_depth, 0.0, 1.0));
    o_color = vec4(rgb, coverage >= 0.0 ? coverage : min(a / 128.0, 1.0));
}
)";

struct Vertex {
    float pos[3];
    float uv[2];
    std::uint32_t rgba;
    std::int8_t normal[4] = {0, 0, 0, 0};  // model space, ~127 long; zero = unlit by dynamic lights
};

GLuint upload(const std::vector<Vertex>& verts) {
    GLuint vao, vbo;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(Vertex)), verts.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, pos));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, uv));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (void*)offsetof(Vertex, rgba));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_BYTE, GL_TRUE, sizeof(Vertex), (void*)offsetof(Vertex, normal));
    return vao;
}

GLenum gl_factor(BlendFactor f) {
    switch (f) {
        case BlendFactor::Zero: return GL_ZERO;
        case BlendFactor::One: return GL_ONE;
        case BlendFactor::SrcAlpha: return GL_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::ConstAlpha: return GL_CONSTANT_ALPHA;
    }
    return GL_ONE;
}

GLenum gl_equation(BlendOp op) {
    switch (op) {
        case BlendOp::Add: return GL_FUNC_ADD;
        case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
        case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
    }
    return GL_FUNC_ADD;
}

// The GS depth buffer is inverted (larger = nearer), so its GEQUAL is "less or equal" here.
GLenum gl_depth_func(DepthMethod m) {
    switch (m) {
        case DepthMethod::Never: return GL_NEVER;
        case DepthMethod::Always: return GL_ALWAYS;
        case DepthMethod::GreaterEqual: return GL_LEQUAL;
        case DepthMethod::Greater: return GL_LESS;
    }
    return GL_LEQUAL;
}

Mat4 rotation_x(float angle) {
    float c = std::cos(angle), s = std::sin(angle);
    return {1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
}

// Half extents of a model-space box (half sizes `h`) after `m`, as a world axis-aligned box.
Vec3 world_half_extent(const Mat4& m, const Vec3& h) {
    Vec3 out{};
    for (int row = 0; row < 3; ++row)
        out[row] = std::fabs(m[row]) * h[0] + std::fabs(m[4 + row]) * h[1] + std::fabs(m[8 + row]) * h[2];
    return out;
}

constexpr std::uint32_t kSpaceLevel = 0x0700001B;   // the level whose sky rotates (View_DrawSky)
constexpr double kStarRotationPerTick = 1.0 / 1440; // radians per 60 Hz tick (2 sky draws per 30 Hz frame)

}  // namespace

std::optional<Fog> level_fog(std::uint32_t level_id) {
    // psiPreGameRun: fog colour (PS2FogR/G/B) and Ps2Far1 per level id; the fog begins at Ps2Far1 / 0x8000.
    struct Entry {
        std::uint32_t id;
        std::uint8_t r, g, b;
        float far1;
    };
    static constexpr Entry table[] = {
        {0x07000002, 0x24, 0x2E, 0x4C, 9.98752e6f}, {0x07000004, 0x11, 0x15, 0x21, 9379776.0f},
        {0x07000005, 0x3A, 0x4D, 0x68, 19118528.0f}, {0x07000006, 0x2E, 0x3C, 0x52, 8059232.0f},
        {0x07000008, 0x3B, 0x50, 0x69, 1.319135e7f}, {0x0700000C, 0xD1, 0xD5, 0xD6, 2.047584e7f},
        {0x0700000D, 0x92, 0x85, 0x69, 1.970784e7f},
    };
    for (const auto& e : table)
        if (e.id == level_id) return Fog{{e.r / 255.0f, e.g / 255.0f, e.b / 255.0f}, e.far1 / 32768.0f};
    return std::nullopt;
}

Vec3 Camera::forward() const {
    return {-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
}

Vec3 Camera::right() const {
    return right_override.value_or(Vec3{std::cos(yaw), 0, -std::sin(yaw)});
}

Mat4 Camera::view() const {
    Vec3 f = forward(), r = right(), u = cross(r, f);
    return {r[0], u[0], -f[0], 0, r[1], u[1], -f[1], 0, r[2], u[2], -f[2], 0, -dot(r, eye), -dot(u, eye), dot(f, eye), 1};
}

LevelRenderer::LevelRenderer(Level& level, const RenderOptions& initial) : options(initial), level_(level) {
    texture_override_dir_ = gl::texture_mod_dir();
    program_ = compile_program(kVertexShader, kFragmentShader);
    u_mvp_ = glGetUniformLocation(program_, "u_mvp");
    u_tint_ = glGetUniformLocation(program_, "u_tint");
    u_atest_ = glGetUniformLocation(program_, "u_atest");
    u_aref_ = glGetUniformLocation(program_, "u_aref");
    u_fog_color_ = glGetUniformLocation(program_, "u_fog_color");
    u_fog_start_ = glGetUniformLocation(program_, "u_fog_start");
    u_ceiling_ = glGetUniformLocation(program_, "u_ceiling");
    u_model_ = glGetUniformLocation(program_, "u_model");
    u_eye_ = glGetUniformLocation(program_, "u_eye");
    u_light_count_ = glGetUniformLocation(program_, "u_light_count");
    u_light_pos_ = glGetUniformLocation(program_, "u_light_pos");
    u_light_col_ = glGetUniformLocation(program_, "u_light_col");
    u_bump_ = glGetUniformLocation(program_, "u_bump");
    u_cutout_ = glGetUniformLocation(program_, "u_cutout");
    u_light_mask_ = glGetUniformLocation(program_, "u_light_mask");
    u_key_ = glGetUniformLocation(program_, "u_key");
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "u_tex"), 0);
    glUniform1i(glGetUniformLocation(program_, "u_nmap"), 1);

    std::uint32_t white = 0xFFFFFFFF;
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    white_.frames = {id};
    const std::uint32_t flat = 0x00FF8080;   // normal (0, 0, 1), no gloss
    glGenTextures(1, &flat_normal_);
    glBindTexture(GL_TEXTURE_2D, flat_normal_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &flat);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    classify_placements();
}

void LevelRenderer::set_level(std::uint32_t level_id) {
    level_id_ = level_id;
    fog_ = level_fog(level_id);
}

void LevelRenderer::set_hidden_placements(std::vector<std::size_t> hide) {
    skipped_.clear();
    const auto& placements = level_.placements();
    for (std::size_t i : hide) {
        if (i < placements.size()) skipped_.insert(&placements[i]);
    }
}

std::array<float, 3> LevelRenderer::clear_color() const {
    return options.fog && fog_ ? fog_->color : std::array<float, 3>{0, 0, 0};
}

Mat4 LevelRenderer::view_projection(const Camera& cam, float aspect) const {
    return mul(perspective(cam.fovy, aspect, near_plane(), far_), cam.view());
}

// Sorts placements into Game_Draw's lists using the model flags (View_AddCels / View_AddObjects):
// 0x1 alpha list, 0x2000 weapon layer, 0x10 never drawn as world geometry; class 0x2A statics are sky
// objects drawn by View_DrawSky in slot order, layer (param 4) 1 before and 0 after the opaque world.
// Object-class instances of is_non_drawable_class (spawn markers, triggers, volumes, emitters, lights)
// are skipped: the original builds gameplay state for them and never draws their marker meshes.
void LevelRenderer::classify_placements() {
    struct SkyEntry {
        Item item;
        std::uint32_t layer;
    };
    std::vector<SkyEntry> sky;
    float reach = 0;  // farthest extent of anything drawn, for the projection's far plane
    if (!level_.map()) return;
    const auto& statics = level_.map()->chunk.statics;
    for (const Placement& p : level_.placements()) {
        const Mesh& mesh = gpu_mesh(p.chunk, p.model);
        if (mesh.batches.empty()) continue;
        const Model& model = level_.chunks()[p.chunk].chunk.models[p.model];
        const StaticInstance& inst = statics[p.instance];
        const GfxMesh& gfx = level_.mesh(p.chunk, p.model);

        Vec3 lo, hi;
        for (int k = 0; k < 3; ++k) lo[k] = gfx.bbox_min[k], hi[k] = gfx.bbox_max[k];
        Vec3 mid = transform_point(p.transform, (lo + hi) * 0.5f);
        Item item{&p, &mesh, mid};
        item.box_center = mid;
        item.half = world_half_extent(p.transform, (hi - lo) * 0.5f);
        reach = std::max(reach, length(mid) + length(hi - lo));

        if (inst.object_class() == kClassSky) {
            item.sky = true;
            item.slot = inst.param(0);
            item.follows_eye = (model.flags & kModelSkyFollowsEye) != 0;
            sky.push_back({item, inst.param(4)});
            continue;
        }
        bool cel = (inst.flags & 0x8000) != 0;
        if (!cel && is_non_drawable_class(inst.object_class())) continue;
        // Script templates are registered as models, then instantiated by EntityStart.
        bool hidden = (model.flags & kModelHidden) || (!cel && ((model.flags & 0x8000) || (inst.flags & 0x2000)));
        if (hidden) hidden_.push_back(item);
        else if (model.flags & kModelWeaponLayer) weapon_.push_back(item);
        else if (model.flags & kModelAlphaList) alpha_.push_back(item);
        else world_.push_back(item);
    }
    // Rooms before the pieces that sit in them. A floor shadow such as 07000002's 'room_dining_shadow'
    // is a nearly clear blended sheet that writes depth just above its floor; placed before its room
    // in the map, it was drawn over the sky and then kept the floor from being drawn under it.
    // [INFERENCE: the original's order within View_AddCels was not read; rooms are the statics with
    // flag 0x4000 (classes 0x47 and 0x23).]
    std::stable_partition(world_.begin(), world_.end(), [&](const Item& item) {
        return (statics[item.placement->instance].flags & 0x4000) != 0;
    });
    fit_key_direction();
    std::stable_sort(sky.begin(), sky.end(), [](const SkyEntry& a, const SkyEntry& b) { return a.item.slot < b.item.slot; });
    for (const auto& s : sky) (s.layer == 1 ? sky_behind_ : sky_front_).push_back(s.item);
    far_ = std::max(2000.0f, reach * 2);
}

// Least-squares fit of baked brightness against the world normal over every world vertex:
// luminance ~ c0 + c . N. The gradient c points at where the level's baked light mostly comes from (the
// sun or moon outdoors, the ceiling lamps indoors); a little "up" keeps it sane where the fit is weak.
void LevelRenderer::fit_key_direction() {
    double ata[4][4] = {}, atb[4] = {};
    for (const Item& item : world_) {
        const Placement& p = *item.placement;
        const GfxMesh& mesh = level_.mesh(p.chunk, p.model);
        const Mat4& m = p.transform;
        for (const auto& b : mesh.batches) {
            for (const auto& v : b.vertices) {
                const float nx = v.normal[0], ny = v.normal[1], nz = v.normal[2];
                double n[3] = {m[0] * nx + m[4] * ny + m[8] * nz, m[1] * nx + m[5] * ny + m[9] * nz,
                               m[2] * nx + m[6] * ny + m[10] * nz};
                const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (len < 1e-6) continue;
                const double row[4] = {1.0, n[0] / len, n[1] / len, n[2] / len};
                const double lum = (0.299 * (v.rgba & 0xFF) + 0.587 * ((v.rgba >> 8) & 0xFF) + 0.114 * ((v.rgba >> 16) & 0xFF)) / 128.0;
                for (int i = 0; i < 4; ++i) {
                    atb[i] += row[i] * lum;
                    for (int j = 0; j < 4; ++j) ata[i][j] += row[i] * row[j];
                }
            }
        }
    }
    double c[4] = {};
    bool solved = ata[0][0] > 0;
    for (int i = 0; i < 4 && solved; ++i) {   // Gaussian elimination with partial pivoting
        int pivot = i;
        for (int r = i + 1; r < 4; ++r)
            if (std::fabs(ata[r][i]) > std::fabs(ata[pivot][i])) pivot = r;
        if (std::fabs(ata[pivot][i]) < 1e-9) { solved = false; break; }
        std::swap(ata[i], ata[pivot]);
        std::swap(atb[i], atb[pivot]);
        for (int r = i + 1; r < 4; ++r) {
            const double f = ata[r][i] / ata[i][i];
            for (int k = i; k < 4; ++k) ata[r][k] -= f * ata[i][k];
            atb[r] -= f * atb[i];
        }
    }
    if (solved)
        for (int i = 3; i >= 0; --i) {
            double sum = atb[i];
            for (int k = i + 1; k < 4; ++k) sum -= ata[i][k] * c[k];
            c[i] = sum / ata[i][i];
        }
    Vec3 key{float(c[1]), float(c[2]) + 0.08f, float(c[3])};
    const float len = length(key);
    key_direction_ = len > 1e-4f ? key * (1.0f / len) : Vec3{0, 1, 0};
    SDL_Log("Baked light fit: direction %.2f %.2f %.2f (gradient %.3f)", key_direction_[0], key_direction_[1],
            key_direction_[2], std::sqrt(c[1] * c[1] + c[2] * c[2] + c[3] * c[3]));
}

void LevelRenderer::set_fog(bool on) {
    if (on && fog_) {
        glUniform3f(u_fog_color_, fog_->color[0], fog_->color[1], fog_->color[2]);
        glUniform1f(u_fog_start_, fog_->start);
    } else {
        glUniform1f(u_fog_start_, 0.0f);
    }
}

void LevelRenderer::apply_material(const Material& m) {
    if (bound_material_ && *bound_material_ == m) return;
    bound_material_ = m;
    if (options.blend && m.blend.enabled) {
        glEnable(GL_BLEND);
        glBlendEquation(gl_equation(m.blend.op));
        GLenum s = gl_factor(m.blend.src), d = gl_factor(m.blend.dst);
        glBlendFuncSeparate(s, d, s, d);
        glBlendColor(0, 0, 0, m.blend.constant);
    } else {
        glDisable(GL_BLEND);
    }
    glDepthMask(m.depth_write ? GL_TRUE : GL_FALSE);
    glDepthFunc(gl_depth_func(m.depth_test));
    glUniform1i(u_atest_, options.alpha_test && m.alpha_test ? int(m.alpha_method) : -1);
    glUniform1f(u_aref_, float(m.alpha_ref));
}

// Which of the runtime lights reach an object, as the shader's bit mask (radiator bits are always set). A light
// reaches it when the path to any of 15 points spread through its bounding box is clear: rooms are separate
// objects, so a flash no longer lights the room on the far side of a wall. Large boxes are sampled inside
// (their geometry is the shell), small props just outside their faces (their geometry is solid).
int LevelRenderer::light_mask(const Vec3& centre, const Vec3& half) const {
    int mask = ~0;
    if (!light_path_clear_) return mask;
    for (std::size_t i = 0; i < shadowed_lights_.size(); ++i) {
        const WorldLight& light = shadowed_lights_[i];
        Vec3 gap{};
        for (int a = 0; a < 3; ++a) gap[a] = std::max(std::fabs(light.position[a] - centre[a]) - half[a], 0.0f);
        bool reached = false;
        if (dot(gap, gap) < light.radius * light.radius) {
            Vec3 reach{};
            for (int a = 0; a < 3; ++a) reach[a] = half[a] * (half[a] > 2.0f ? 0.65f : 1.15f) + (half[a] > 2.0f ? 0.0f : 0.1f);
            reached = light_path_clear_(light.position, centre);
            for (int k = 0; k < 6 && !reached; ++k) {
                Vec3 target = centre;
                target[k / 2] += (k & 1 ? -1.0f : 1.0f) * reach[k / 2];
                reached = light_path_clear_(light.position, target);
            }
            for (int k = 0; k < 8 && !reached; ++k) {
                const Vec3 target{centre[0] + (k & 1 ? -0.8f : 0.8f) * reach[0], centre[1] + (k & 2 ? -0.8f : 0.8f) * reach[1],
                                  centre[2] + (k & 4 ? -0.8f : 0.8f) * reach[2]};
                reached = light_path_clear_(light.position, target);
            }
        }
        if (!reached) mask &= ~(1 << int(i));
    }
    return mask;
}

// Runtime lights first, then the nearest map radiators (detail only), 12 in all, uploaded once per draw call.
void LevelRenderer::upload_lights(const Camera& cam) {
    constexpr std::size_t kMax = 12;
    auto reach = [&](const WorldLight* l) { return length(l->position - cam.eye) - l->radius; };
    auto nearest = [&](const std::vector<WorldLight>& from, std::size_t room) {
        std::vector<const WorldLight*> picked;
        for (const WorldLight& l : from)
            if (l.radius > 0.0f) picked.push_back(&l);
        if (picked.size() > room) {
            std::partial_sort(picked.begin(), picked.begin() + std::ptrdiff_t(room), picked.end(),
                              [&](const WorldLight* x, const WorldLight* y) { return reach(x) < reach(y); });
            picked.resize(room);
        }
        return picked;
    };
    const float bump = options.surface_detail ? 1.0f : 0.0f;
    float pos[kMax * 4] = {}, col[kMax * 4] = {};
    std::size_t count = 0;
    auto add = [&](const std::vector<const WorldLight*>& list, float full) {
        for (const WorldLight* l : list) {
            for (int k = 0; k < 3; ++k) pos[count * 4 + k] = l->position[k], col[count * 4 + k] = l->color[k];
            pos[count * 4 + 3] = l->radius;
            col[count * 4 + 3] = full;
            ++count;
        }
    };
    const auto dynamic = nearest(lights_, 8);
    add(dynamic, 1.0f);
    shadowed_lights_.clear();
    for (const WorldLight* l : dynamic) shadowed_lights_.push_back(*l);
    if (bump > 0.0f) add(nearest(radiators_, kMax - count), 0.0f);
    active_lights_ = int(count);
    glUniform1i(u_light_mask_, ~0);
    glUniform3f(u_eye_, cam.eye[0], cam.eye[1], cam.eye[2]);
    if (active_lights_ > 0) {
        glUniform4fv(u_light_pos_, active_lights_, pos);
        glUniform4fv(u_light_col_, active_lights_, col);
    }
    glUniform1i(u_light_count_, active_lights_);
    active_bump_ = bump;
    glUniform4f(u_key_, key_direction_[0], key_direction_[1], key_direction_[2], 0.7f);
}

void LevelRenderer::draw_items(const std::vector<Item>& items, const Camera& cam, const Mat4& vp, bool fogged) {
    set_fog(options.fog && fogged);
    // Sky lists hold only sky objects (never lit). See-through batches are not lit either: glow cards, mist and
    // light shafts are near-invisible additive or translucent planes, and a point light turns the slice of such a
    // plane inside its radius into a bright disc hanging in the air.
    const bool backdrop = !items.empty() && items.front().sky;
    int lit = -1, cutout = 0;
    glUniform1i(u_cutout_, 0);
    const std::uint64_t tick = options.animate ? ticks_ : 0;
    for (const Item& item : items) {
        if (skipped_.count(item.placement) != 0) continue;  // taken over by draw_objects
        Mat4 model = item.placement->transform;
        if (item.sky) {
            if (level_id_ == kSpaceLevel)
                model = mul(rotation_x(float(double(ticks_) * kStarRotationPerTick)), model);
            if (item.follows_eye) {
                model[12] = cam.eye[0];
                model[13] = cam.eye[1];
                model[14] = cam.eye[2];
            }
        }
        Mat4 mvp = mul(vp, model);
        glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, mvp.data());
        glUniformMatrix4fv(u_model_, 1, GL_FALSE, model.data());
        if (!shadowed_lights_.empty()) glUniform1i(u_light_mask_, item.sky ? ~0 : light_mask(item.box_center, item.half));
        glUniform3f(u_tint_, item.tint[0], item.tint[1], item.tint[2]);
        glBindVertexArray(item.mesh->vao);
        for (const Batch& b : item.mesh->batches) {
            apply_material(b.material);
            // Most opaque world batches also have GS blending on, so "blended" alone is no test: additive
            // batches and those that leave the depth buffer alone are the see-through ones.
            const bool see_through = options.blend && b.material.blend.enabled &&
                                     (b.material.blend.dst == BlendFactor::One || !b.material.depth_write);
            const int want = !backdrop && !see_through;
            if (want != lit) {
                lit = want;
                glUniform1i(u_light_count_, lit ? active_lights_ : 0);
                glUniform1f(u_bump_, lit ? active_bump_ : 0.0f);
            }
            // Cut-outs under MSAA: coverage replaces the blend (see GpuTexture::cutout).
            const int want_cutout = gl::alpha_to_coverage() && b.texture->cutout && b.material.alpha_test &&
                                    b.material.depth_write && !see_through;
            if (want_cutout != cutout) {
                cutout = want_cutout;
                glUniform1i(u_cutout_, cutout);
                if (cutout) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
                else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
            }
            if (cutout) {
                glDisable(GL_BLEND);
                bound_material_.reset();   // the next batch must set its blend state again
            }
            if (lit && active_bump_ > 0.0f) {
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, b.texture->normal ? b.texture->normal : flat_normal_);
                glActiveTexture(GL_TEXTURE0);
            }
            glBindTexture(GL_TEXTURE_2D, b.texture->at(tick));
            glDrawArrays(GL_TRIANGLES, b.first, b.count);
        }
    }
    if (cutout) {
        glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glUniform1i(u_cutout_, 0);
    }
}

void LevelRenderer::draw(const Camera& cam, float aspect, bool collision_wireframe) {
    glUseProgram(program_);
    glUniform1f(u_ceiling_, options.hdr ? 16.0f : 1.0f);
    // The shader always declares the normal-map sampler, so unit 1 needs a complete texture even for the
    // batches that never sample it (sky, see-through, surface detail off). Left unbound, the driver warns
    // that the unit is unloadable on every such draw.
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, flat_normal_);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
    bound_material_.reset();
    const Mat4 vp = view_projection(cam, aspect);
    upload_lights(cam);

    if (options.sky) draw_items(sky_behind_, cam, vp, true);
    draw_items(world_, cam, vp, true);
    if (options.hidden) draw_items(hidden_, cam, vp, true);
    if (options.sky) draw_items(sky_front_, cam, vp, false);

    // psiSetUpColourBlend(1) pass: farthest first (View_AddObjects sorts on -distance^2).
    std::vector<Item> alpha = alpha_;
    std::sort(alpha.begin(), alpha.end(), [&](const Item& a, const Item& b) {
        return length(a.center - cam.eye) > length(b.center - cam.eye);
    });
    draw_items(alpha, cam, vp, false);

    if (!weapon_.empty()) {
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT);
        bound_material_.reset();
        draw_items(weapon_, cam, vp, false);
    }

    apply_material(Material{});
    set_fog(false);
    if (collision_wireframe) {
        glUniform3f(u_tint_, 1, 1, 1);
        glUniform1i(u_light_count_, 0);
        glUniform1f(u_bump_, 0.0f);
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        glEnable(GL_POLYGON_OFFSET_LINE);
        glPolygonOffset(-1.0f, -1.0f);
        glBindTexture(GL_TEXTURE_2D, white_.frames[0]);
        for (const auto& p : level_.placements()) {
            const Mesh& mesh = collision_mesh(p.chunk, p.model);
            if (mesh.batches.empty()) continue;
            Mat4 mvp = mul(vp, p.transform);
            glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, mvp.data());
            glBindVertexArray(mesh.vao);
            glDrawArrays(GL_TRIANGLES, 0, mesh.batches[0].count);
        }
        glDisable(GL_POLYGON_OFFSET_LINE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    }
    glDepthFunc(GL_LESS);
    bound_material_.reset();
}

void LevelRenderer::draw_objects(const Camera& cam, float aspect, const std::vector<ObjectDraw>& objects) {
    if (objects.empty()) return;
    glUseProgram(program_);
    glUniform1f(u_ceiling_, options.hdr ? 16.0f : 1.0f);
    // The shader always declares the normal-map sampler, so unit 1 needs a complete texture even for the
    // batches that never sample it (sky, see-through, surface detail off). Left unbound, the driver warns
    // that the unit is unloadable on every such draw.
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, flat_normal_);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
    bound_material_.reset();
    const Mat4 vp = view_projection(cam, aspect);
    upload_lights(cam);
    std::vector<Placement> placements;
    placements.reserve(objects.size());
    for (const ObjectDraw& o : objects) placements.push_back({o.chunk, o.model, 0, o.transform});
    std::vector<Item> items;
    for (std::size_t i = 0; i < placements.size(); ++i) {
        const Placement& p = placements[i];
        const Mesh& mesh = gpu_mesh(p.chunk, p.model);
        if (mesh.batches.empty()) continue;
        const GfxMesh& gfx = level_.mesh(p.chunk, p.model);
        Vec3 lo, hi;
        for (int k = 0; k < 3; ++k) lo[k] = gfx.bbox_min[k], hi[k] = gfx.bbox_max[k];
        Item item{&p, &mesh, {p.transform[12], p.transform[13], p.transform[14]}};
        item.box_center = transform_point(p.transform, (lo + hi) * 0.5f);
        item.half = world_half_extent(p.transform, (hi - lo) * 0.5f);
        item.tint = objects[i].tint;
        items.push_back(item);
    }
    std::sort(items.begin(), items.end(), [&](const Item& a, const Item& b) {
        return length(a.center - cam.eye) > length(b.center - cam.eye);
    });
    draw_items(items, cam, vp, true);
    apply_material(Material{});
    glDepthFunc(GL_LESS);
    bound_material_.reset();
}

const LevelRenderer::GpuTexture* LevelRenderer::texture(std::size_t chunk, std::int32_t index) {
    const auto& file = level_.chunks()[chunk];
    const auto& textures = file.chunk.textures;
    if (index < 0 || std::size_t(index) >= textures.size()) return &white_;
    auto key = std::pair{chunk, index};
    if (auto it = textures_.find(key); it != textures_.end()) return &it->second;
    const Texture& t = textures[std::size_t(index)];
    int ignored_w = 0, ignored_h = 0;
    const auto replacement =
        load_texture_override(texture_override_dir_, file.entry.hash, index, t, "", ignored_w, ignored_h);
    const auto scale = replacement.empty() ? 1u : 2u;
    GpuTexture& out = textures_[key];
    out.frame_ticks = t.frame_ticks;
    {
        // Cut-out: holes plus solid texels with almost nothing in between (stored alpha is min(255, 2a)).
        std::size_t holes = 0, partial = 0;
        const std::size_t texels = std::size_t(t.width) * t.height;
        for (std::size_t i = 0; i < texels; ++i) {
            const std::uint32_t alpha = t.rgba[i] >> 24;
            holes += alpha < 16;
            partial += alpha >= 16 && alpha < 224;
        }
        out.cutout = texels > 0 && holes * 200 > texels && partial * 12 < texels;
    }
    out.frames.resize(t.frames);
    glGenTextures(GLsizei(t.frames), out.frames.data());
    for (std::uint32_t f = 0; f < t.frames; ++f) {
        glBindTexture(GL_TEXTURE_2D, out.frames[f]);
        const void* pixels = replacement.empty() ? static_cast<const void*>(t.frame_pixels(f)) : replacement.data();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(t.width * scale), GLsizei(t.height * scale), 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, pixels);
        filter_bound_texture(options.mipmaps);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    // Surface detail map: authored <hash>-<index>-n.png (+ optional -s.png mask), else generated from the
    // colour texture. Animated textures stay flat.
    if (t.frames == 1 && t.width > 1 && t.height > 1) {
        int nw = 0, nh = 0, sw = 0, sh = 0;
        auto normal = load_texture_override(texture_override_dir_, file.entry.hash, index, t, "-n", nw, nh);
        const std::uint8_t* colour = replacement.empty() ? reinterpret_cast<const std::uint8_t*>(t.frame_pixels(0))
                                                          : replacement.data();
        const auto generated = generate_normal_map(colour, int(t.width * scale), int(t.height * scale));
        if (normal.empty()) {
            normal = generated;
            nw = int(t.width * scale), nh = int(t.height * scale);
        } else {
            const auto mask = load_texture_override(texture_override_dir_, file.entry.hash, index, t, "-s", sw, sh);
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x) {
                    std::uint8_t& a = normal[(std::size_t(y) * nw + x) * 4 + 3];
                    if (!mask.empty()) a = mask[(std::size_t(y * sh / nh) * sw + std::size_t(x * sw / nw)) * 4];
                    else a = generated[(std::size_t(y * int(t.height * scale) / nh) * (t.width * scale) +
                                        std::size_t(x * int(t.width * scale) / nw)) * 4 + 3];
                }
        }
        glGenTextures(1, &out.normal);
        glBindTexture(GL_TEXTURE_2D, out.normal);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, nw, nh, 0, GL_RGBA, GL_UNSIGNED_BYTE, normal.data());
        filter_bound_texture(true);   // always mipmapped: unfiltered bump shimmers at a distance
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    return &out;
}

const LevelRenderer::Mesh& LevelRenderer::gpu_mesh(std::size_t chunk, std::size_t model) {
    auto key = std::pair{chunk, model};
    if (auto it = meshes_.find(key); it != meshes_.end()) return it->second;
    Mesh& out = meshes_[key];
    const GfxMesh& mesh = level_.mesh(chunk, model);
    std::vector<Vertex> verts;
    for (const auto& b : mesh.batches) {
        Batch gb{texture(chunk, b.texture), b.material, GLsizei(verts.size()), GLsizei(b.indices.size())};
        for (auto i : b.indices) {
            const auto& v = b.vertices[i];
            verts.push_back({{v.pos[0], v.pos[1], v.pos[2]}, {v.uv[0], v.uv[1]}, v.rgba,
                             {v.normal[0], v.normal[1], v.normal[2], 0}});
        }
        if (gb.count) out.batches.push_back(gb);
    }
    if (!verts.empty()) out.vao = upload(verts);
    return out;
}

const LevelRenderer::Mesh& LevelRenderer::collision_mesh(std::size_t chunk, std::size_t model) {
    auto key = std::pair{chunk, model};
    if (auto it = coll_meshes_.find(key); it != coll_meshes_.end()) return it->second;
    Mesh& out = coll_meshes_[key];
    const Bytes block = level_.chunks()[chunk].chunk.models[model].collision;
    if (block.empty()) return out;
    std::vector<Vertex> verts;
    for (const auto& t : parse_collision(block).tris) {
        // Vertex colours are doubled in the shader, so 0x80 = full intensity.
        // Green = floor, red = wall, blue = material bits 0xC0 (shoot-through).
        std::uint32_t rgba = (t.material & 0xC0) ? 0xFF800000u : t.normal[1] > 0.7f ? 0xFF008000u : 0xFF000080u;
        for (const auto& v : t.v) verts.push_back({{v[0], v[1], v[2]}, {0, 0}, rgba, {0, 0, 0, 0}});
    }
    out.batches.push_back({&white_, Material{}, 0, GLsizei(verts.size())});
    out.vao = upload(verts);
    return out;
}

}  // namespace nf
