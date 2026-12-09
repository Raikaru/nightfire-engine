#include "driving/particles.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "driving/driving_level.hpp"
#include "render/gl.hpp"

namespace nf::driving {
using namespace nf::gl;

namespace {

struct BillboardVertex {
    float pos[3];
    float uv[2];
    std::uint32_t rgba;
};

const char* kParticleVertex = R"(#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_rgba;
uniform mat4 u_mvp;
out vec2 v_uv;
out vec4 v_color;
void main() {
    v_uv = a_uv;
    v_color = a_rgba;
    gl_Position = u_mvp * vec4(a_pos, 1.0);
}
)";

const char* kParticleFragment = R"(#version 330 core
in vec2 v_uv;
in vec4 v_color;
uniform sampler2D u_tex;
out vec4 o_color;
void main() {
    o_color = v_color * texture(u_tex, v_uv);
}
)";

}  // namespace

ParticleRenderer::ParticleRenderer(DrivingLevel& level) {
    // Pack the generic soft sprite and the three wake textures into one
    // texture so the sorted billboards still draw in one batch.
    constexpr int cell = 64, pitch = 2 * cell;
    std::array<std::uint32_t, pitch * pitch> atlas{};
    const auto place = [&](std::size_t kind, const SshMip& source) {
        if (source.width < 2 || source.height < 2 || source.width > cell || source.height > cell) return;
        const int x = int(kind % 2) * cell, y = int(kind / 2) * cell;
        for (std::size_t row = 0; row < source.height; ++row)
            std::copy_n(source.rgba.begin() + row * source.width, source.width, atlas.begin() + (y + row) * pitch + x);
        sprite_uvs_[kind] = {(x + 0.5f) / pitch, (y + 0.5f) / pitch,
                            (x + source.width - 0.5f) / pitch, (y + source.height - 0.5f) / pitch};
    };
    SshMip soft{cell, cell, std::vector<std::uint32_t>(cell * cell)};
    for (int y = 0; y < cell; ++y)
        for (int x = 0; x < cell; ++x) {
            const float dx = (float(x) - 31.5f) / 32.0f, dy = (float(y) - 31.5f) / 32.0f;
            const float d = std::sqrt(dx * dx + dy * dy);
            const auto alpha = std::uint32_t(std::clamp(1.0f - d, 0.0f, 1.0f) * 255.0f);
            soft.rgba[y * cell + x] = 0x00ffffffu | alpha << 24;
        }
    place(0, soft);
    std::fill(sprite_uvs_.begin() + 1, sprite_uvs_.end(), sprite_uvs_[0]);
    constexpr std::string_view path = "data\\render\\partic02.ssh";
    if (level.desc().viv == "MIS11" && level.has_file(path)) {
        const auto sprites = parse_ssh(level.read_file(path));
        constexpr std::array<std::string_view, 3> wake_images{"buba", "smk4", "wtr3"};
        for (std::size_t i = 0; i < wake_images.size(); ++i)
            if (const auto shape = sprites.find(wake_images[i]); shape && sprites.images[*shape].sprite)
                place(i + 1, crop_sprite(sprites, sprites.images[*shape]));
    }
    program_ = compile_program(kParticleVertex, kParticleFragment);
    u_mvp_ = glGetUniformLocation(program_, "u_mvp");
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "u_tex"), 0);
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pitch, pitch, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    // The game's own effect textures: the particle atlas and, from the shared sheet, the snowmobile gun's
    // bullet streak and the three muzzle flash starbursts.
    const auto load = [&](std::string_view file, std::string_view image, std::uint32_t& texture) {
        if (!level.has_file(file)) return;
        const auto sheet = parse_ssh(level.read_file(file));
        const auto shape = sheet.find(image);
        if (!shape) return;
        const SshImage& source = sheet.images[*shape];
        const SshMip pixels = source.sprite ? crop_sprite(sheet, source)
                                            : SshMip{source.width, source.height, source.rgba};
        if (pixels.width < 2 || pixels.height < 2) return;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(pixels.width), GLsizei(pixels.height), 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, pixels.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    load("data\\render\\sav_partic01.ssh", "MAIN", fx_textures_[0]);
    load("data\\render\\common.ssh", "otrc", fx_textures_[1]);
    load("data\\render\\common.ssh", "flb1", fx_textures_[2]);
    load("data\\render\\common.ssh", "flb2", fx_textures_[3]);
    load("data\\render\\common.ssh", "fla5", fx_textures_[4]);
}

ParticleRenderer::~ParticleRenderer() {
    glDeleteTextures(1, &texture_);
    for (const std::uint32_t texture : fx_textures_)
        if (texture) glDeleteTextures(1, &texture);
    GLuint buffers[1] = {vbo_};
    glDeleteBuffers(1, buffers);
    glDeleteVertexArrays(1, &vao_);
    glDeleteProgram(program_);
}

void ParticleRenderer::draw_flash(const Mat4& projection, const Vec3& position, float half, unsigned variant) {
    const std::uint32_t texture = fx_textures_[2 + variant % 3];
    if (!texture) return;
    // A random quarter-turn of the unit square each frame; colour 1.0, alpha 0x68 of 0x80.
    const float corners[4][2] = {{-half, -half}, {half, -half}, {half, half}, {-half, half}};
    const float uvs[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    const unsigned turn = variant / 3 % 4;
    BillboardVertex verts[6];
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    for (int k = 0; k < 6; ++k) {
        const int c = idx[k];
        verts[k] = {{position[0] + corners[c][0], position[1] + corners[c][1], position[2]},
                    {uvs[(unsigned(c) + turn) % 4][0], uvs[(unsigned(c) + turn) % 4][1]}, 0xCFFFFFFFu};
    }
    glUseProgram(program_);
    glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, projection.data());
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof verts, verts, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BillboardVertex), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(BillboardVertex), reinterpret_cast<void*>(12));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(BillboardVertex), reinterpret_cast<void*>(20));
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

void ParticleRenderer::draw(const ParticleSystem& system, const Mat4& vp, const Vec3& eye, const Vec3& right,
                            const Vec3& up) {
    const Vec3 forward = cross(right, up);
    // The game's effects: atlas sprites (alpha blended, then the additive ones) and the bullet streaks.
    const auto batch = [&](std::uint32_t texture, const std::vector<BillboardVertex>& quads, bool additive) {
        if (!texture || quads.empty()) return;
        glUseProgram(program_);
        glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, vp.data());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(quads.size() * sizeof(BillboardVertex)), quads.data(), GL_STREAM_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BillboardVertex), nullptr);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(BillboardVertex), reinterpret_cast<void*>(12));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(BillboardVertex), reinterpret_cast<void*>(20));
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
        glDrawArrays(GL_TRIANGLES, 0, GLsizei(quads.size()));
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
    };
    const auto quad = [](std::vector<BillboardVertex>& out, const Vec3 corners[4], const float uvs[4][2],
                         std::uint32_t rgba) {
        for (const int k : {0, 1, 2, 0, 2, 3})
            out.push_back({{corners[k][0], corners[k][1], corners[k][2]}, {uvs[k][0], uvs[k][1]}, rgba});
    };
    std::vector<ParticleSystem::FxSprite> effects = system.effect_sprites();
    std::ranges::sort(effects, [&](const auto& a, const auto& b) {
        return dot(a.pos - eye, forward) > dot(b.pos - eye, forward);
    });
    std::vector<BillboardVertex> blended, added, streaks;
    for (const ParticleSystem::FxSprite& s : effects) {
        const float c = std::cos(s.angle) * s.half, n = std::sin(s.angle) * s.half;
        const Vec3 across = right * c + up * n, along = up * c - right * n;
        const Vec3 corners[4] = {s.pos - across + along, s.pos + across + along, s.pos + across - along,
                                 s.pos - across - along};
        const float uvs[4][2] = {{s.u0, s.v0}, {s.u0 + s.uv, s.v0}, {s.u0 + s.uv, s.v0 + s.uv}, {s.u0, s.v0 + s.uv}};
        quad(s.additive ? added : blended, corners, uvs, s.rgba);
    }
    for (const ParticleSystem::Tracer& t : system.tracers()) {
        // One quad facing the camera around its long axis, u running from the head to the tail.
        // BulletStreakWidth 0.014 (half-width) and colour 210, 140, 45.
        const Vec3 axis = t.head - t.tail;
        const Vec3 side_raw = cross(axis, t.head - eye);
        const float side_length = length(side_raw);
        if (side_length < 1e-5f) continue;
        const Vec3 side = side_raw * (0.014f / side_length);
        const Vec3 corners[4] = {t.head - side, t.head + side, t.tail + side, t.tail - side};
        const float uvs[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
        quad(streaks, corners, uvs, 210u | 140u << 8 | 45u << 16 | 255u << 24);
    }
    batch(fx_textures_[0], blended, false);
    batch(fx_textures_[0], added, true);
    batch(fx_textures_[1], streaks, true);
    std::vector<ParticleSystem::Sprite> sprites = system.sprites();
    if (sprites.empty()) return;
    std::ranges::sort(sprites, [&](const auto& a, const auto& b) {
        return dot(a.pos - eye, forward) > dot(b.pos - eye, forward);
    });
    std::vector<BillboardVertex> verts;
    verts.reserve(sprites.size() * 6);
    for (const ParticleSystem::Sprite& s : sprites) {
        const float h = s.size * 0.5f;
        Vec3 width = right * h, height = up * h;
        const float x = dot(right, s.streak), y = dot(up, s.streak);
        const float screen_length = std::hypot(x, y);
        if (screen_length > 0.001f) {
            width = (right * y - up * x) * (h / screen_length);
            height = (right * x + up * y) * (h / screen_length + 0.5f);
        }
        const Vec3 corners[4] = {s.pos - width - height, s.pos + width - height, s.pos + width + height,
                                 s.pos - width + height};
        const auto& uv = sprite_uvs_[std::size_t(s.image)];
        const float uvs[4][2] = {{uv[0], uv[1]}, {uv[2], uv[1]}, {uv[2], uv[3]}, {uv[0], uv[3]}};
        const int idx[6] = {0, 1, 2, 0, 2, 3};
        for (int k : idx) {
            BillboardVertex v;
            v.pos[0] = corners[k][0];
            v.pos[1] = corners[k][1];
            v.pos[2] = corners[k][2];
            v.uv[0] = uvs[k][0];
            v.uv[1] = uvs[k][1];
            v.rgba = s.rgba;
            verts.push_back(v);
        }
    }
    glUseProgram(program_);
    glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, vp.data());
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(BillboardVertex)), verts.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BillboardVertex), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(BillboardVertex), reinterpret_cast<void*>(12));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(BillboardVertex), reinterpret_cast<void*>(20));
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(verts.size()));
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

}  // namespace nf::driving
