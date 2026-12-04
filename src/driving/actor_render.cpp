#include "driving/actor_render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace nf::driving {
using namespace nf::gl;

namespace {

// Layout of the uploaded vertex; the bone indices travel as unnormalised bytes (floats in the shader).
struct GpuVertex {
    float position[3];
    float normal[3];
    float uv[2];
    float weight[3];
    std::uint8_t bone[4];
};

const char* kActorVertex = R"(#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_weight;
layout(location = 4) in vec4 a_bone;
uniform mat4 u_bones[64];
uniform mat4 u_world;
uniform mat4 u_view_projection;
out vec2 v_uv;
out vec3 v_normal;
void main() {
    vec4 p = vec4(0.0);
    vec3 n = vec3(0.0);
    for (int k = 0; k < 3; ++k) {
        mat4 m = u_bones[int(a_bone[k] + 0.5)];
        p += a_weight[k] * (m * vec4(a_pos, 1.0));
        n += a_weight[k] * (mat3(m) * a_normal);
    }
    v_uv = a_uv;
    v_normal = mat3(u_world) * n;
    gl_Position = u_view_projection * (u_world * vec4(p.xyz, 1.0));
}
)";

const char* kActorFragment = R"(#version 330 core
in vec2 v_uv;
in vec3 v_normal;
uniform sampler2D u_tex;
uniform vec3 u_ambient;
uniform vec3 u_light_dir;
uniform vec3 u_light_colour;
out vec4 o_color;
void main() {
    vec3 n = normalize(v_normal);
    vec3 light = u_ambient + u_light_colour * max(dot(n, u_light_dir), 0.0);
    o_color = vec4(texture(u_tex, v_uv).rgb * light, 1.0);
}
)";

GLuint make_texture(std::uint32_t width, std::uint32_t height, const std::uint32_t* rgba) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(width), GLsizei(height), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    filter_bound_texture(true);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);  // h_snowt3 runs outside 0..1
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return texture;
}

}  // namespace

Mat4 actor_world_matrix(const Vec3& position, float yaw, float scale) {
    const float s = std::sin(yaw) * scale, c = std::cos(yaw) * scale;
    return {c, 0, -s, 0, 0, scale, 0, 0, s, 0, c, 0, position[0], position[1], position[2], 1};
}

ActorRenderer::ActorRenderer() {
    program_ = compile_program(kActorVertex, kActorFragment);
    u_bones_ = glGetUniformLocation(program_, "u_bones");
    u_world_ = glGetUniformLocation(program_, "u_world");
    u_view_projection_ = glGetUniformLocation(program_, "u_view_projection");
    u_ambient_ = glGetUniformLocation(program_, "u_ambient");
    u_light_dir_ = glGetUniformLocation(program_, "u_light_dir");
    u_light_colour_ = glGetUniformLocation(program_, "u_light_colour");
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "u_tex"), 0);
    glActiveTexture(GL_TEXTURE0);
    const std::uint32_t white = 0xFFFFFFFFu;
    white_ = make_texture(1, 1, &white);
}

ActorRenderer::~ActorRenderer() {
    for (const GpuModel& model : models_)
        for (const GpuMesh& mesh : model.meshes) {
            const GLuint buffers[2] = {mesh.vbo, mesh.ebo};
            glDeleteBuffers(2, buffers);
            glDeleteVertexArrays(1, &mesh.vao);
            if (mesh.texture != white_) glDeleteTextures(1, &mesh.texture);
        }
    glDeleteTextures(1, &white_);
    glDeleteProgram(program_);
}

ActorRenderer::Handle ActorRenderer::upload(const EaglModel& model, std::span<const EaglTexture> textures) {
    if (model.bone_count > kMaxBones) throw std::runtime_error("ActorRenderer: model " + model.name + " has too many bones");
    GpuModel gpu;
    gpu.bones = model.bone_count;
    glActiveTexture(GL_TEXTURE0);
    std::vector<GpuVertex> vertices;
    for (std::size_t i = 0; i < model.meshes.size(); ++i) {
        const EaglMesh& mesh = model.meshes[i];
        vertices.clear();
        vertices.reserve(mesh.vertices.size());
        for (const EaglVertex& v : mesh.vertices)
            vertices.push_back({{v.position[0], v.position[1], v.position[2]},
                                {v.normal[0], v.normal[1], v.normal[2]},
                                {v.uv[0], v.uv[1]},
                                {v.weight[0], v.weight[1], v.weight[2]},
                                {v.bone[0], v.bone[1], v.bone[2], 0}});
        GpuMesh out;
        out.count = GLsizei(mesh.indices.size());
        glGenVertexArrays(1, &out.vao);
        glBindVertexArray(out.vao);
        glGenBuffers(1, &out.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, out.vbo);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vertices.size() * sizeof(GpuVertex)), vertices.data(), GL_STATIC_DRAW);
        glGenBuffers(1, &out.ebo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, out.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(mesh.indices.size() * sizeof(std::uint16_t)),
                     mesh.indices.data(), GL_STATIC_DRAW);
        const auto attribute = [](GLuint index, GLint size, GLenum type, std::size_t offset) {
            glEnableVertexAttribArray(index);
            glVertexAttribPointer(index, size, type, GL_FALSE, sizeof(GpuVertex), reinterpret_cast<const void*>(offset));
        };
        attribute(0, 3, GL_FLOAT, offsetof(GpuVertex, position));
        attribute(1, 3, GL_FLOAT, offsetof(GpuVertex, normal));
        attribute(2, 2, GL_FLOAT, offsetof(GpuVertex, uv));
        attribute(3, 3, GL_FLOAT, offsetof(GpuVertex, weight));
        attribute(4, 4, GL_UNSIGNED_BYTE, offsetof(GpuVertex, bone));
        glBindVertexArray(0);
        const bool textured = i < textures.size() && textures[i].width && textures[i].height &&
                              textures[i].rgba.size() >= std::size_t(textures[i].width) * textures[i].height;
        out.texture = textured ? make_texture(textures[i].width, textures[i].height, textures[i].rgba.data()) : white_;
        gpu.meshes.push_back(out);
    }
    models_.push_back(std::move(gpu));
    return {models_.size() - 1};
}

void ActorRenderer::draw(Handle model, std::span<const Mat4> skin, const Mat4& world, const Mat4& view_projection,
                         const ActorLight& light) const {
    const GpuModel& gpu = models_.at(model.id);
    if (skin.size() < gpu.bones) throw std::runtime_error("ActorRenderer: fewer skinning matrices than the model uses");
    glUseProgram(program_);
    glUniformMatrix4fv(u_bones_, GLsizei(std::min(skin.size(), kMaxBones)), GL_FALSE, skin.front().data());
    glUniformMatrix4fv(u_world_, 1, GL_FALSE, world.data());
    glUniformMatrix4fv(u_view_projection_, 1, GL_FALSE, view_projection.data());
    const float len = length(light.direction);
    const Vec3 dir = len > 1e-6f ? light.direction * (1.0f / len) : Vec3{0, 1, 0};
    glUniform3f(u_ambient_, light.ambient[0], light.ambient[1], light.ambient[2]);
    glUniform3f(u_light_dir_, dir[0], dir[1], dir[2]);
    glUniform3f(u_light_colour_, light.colour[0], light.colour[1], light.colour[2]);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    if (cull_backfaces) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(mirrored_view ? GL_CW : GL_CCW);
    } else {
        glDisable(GL_CULL_FACE);
    }
    glActiveTexture(GL_TEXTURE0);
    for (const GpuMesh& mesh : gpu.meshes) {
        glBindTexture(GL_TEXTURE_2D, mesh.texture);
        glBindVertexArray(mesh.vao);
        glDrawElements(GL_TRIANGLES, mesh.count, GL_UNSIGNED_SHORT, nullptr);
    }
    glBindVertexArray(0);
    if (cull_backfaces) {
        glFrontFace(GL_CCW);
        glDisable(GL_CULL_FACE);
    }
}

}  // namespace nf::driving
