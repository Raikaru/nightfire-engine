#include "render/character_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace nf {

using namespace gl;

namespace {

constexpr int kMaxBones = 96;

const char* kVertexShader = R"(#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in float a_weight;
layout(location = 4) in vec4 a_bone;
uniform mat4 u_mvp;
uniform mat4 u_world;       // object -> world (the original folds this into the root bone matrix)
uniform mat4 u_bones[96];
uniform float u_bone_visible[96];
uniform int u_lights;
uniform vec3 u_light_pos[2];        // world space (TLight)
uniform vec3 u_light_col[2];        // TColor0/1 rgb, 0..255 (colour * intensity)
uniform float u_light_inv_r2[2];    // TColor0/1 w = 1 / radius^2
uniform vec3 u_tint;                // TAmbient rgb, 0..1
uniform int u_directional_count;
uniform vec3 u_directional_dir[2], u_directional_col[2];
uniform vec4 u_ground_tint;
uniform vec3 u_cam_right;           // camera right in world space (PS2Viewer view row 0)
uniform vec3 u_cam_up;              // camera up in world space (view row 1)
uniform float u_env;                // model box flag: ST from the camera axes, not the vertex UVs
uniform int u_pixel_lit;            // 1: the lights are evaluated per pixel in the fragment shader instead
out vec2 v_uv;
out vec3 v_color;                   // GS RGBAQ / 128: 1.0 = texture unchanged, 255 -> ~2.0
out vec3 v_world;
out vec3 v_n;
void main() {
    int bone0 = int(a_bone.x + 0.5), bone1 = int(a_bone.y + 0.5);
    mat4 m0 = u_bones[bone0], m1 = u_bones[bone1];
    float w0 = a_weight * u_bone_visible[bone0], w1 = (1.0 - a_weight) * u_bone_visible[bone1];
    float weight = w0 + w1;
    if (weight <= 0.00001) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        v_uv = a_uv;
        v_color = vec3(0.0);
        v_world = vec3(0.0);
        v_n = vec3(0.0);
        return;
    }
    w0 /= weight;
    w1 /= weight;
    vec4 p = vec4(a_pos, 1.0);
    vec3 skinned = w0 * (m0 * p).xyz + w1 * (m1 * p).xyz;
    gl_Position = u_mvp * vec4(skinned, 1.0);

    // _$ROTATE_LIGHT (VU1): colour = tint * vertex colour (255) + sum_i TColor_i * max(a_i * (N . d_i), 0) with
    // d_i = TLight_i - P, a_i = max(1 / |d_i|^2 - 1 / r_i^2, 0), N = the FTOI0 normal / 128 (bone 0 rotation),
    // clamped to 255 before the GS modulates the texture with it (0x80 = 1.0).
    vec3 world = (u_world * vec4(skinned, 1.0)).xyz;
    vec3 n = mat3(u_world) * (w0 * (mat3(m0) * a_normal) + w1 * (mat3(m1) * a_normal)) * (127.0 / 128.0);
    // Environment-mapped rigid parts build ST from the camera axes that FillMatrixChainRot uploads.
    v_uv = mix(a_uv, vec2(dot(n, u_cam_right), dot(n, u_cam_up)) + 0.5, u_env);
    vec3 colour = mix(u_tint, u_ground_tint.rgb, u_ground_tint.a * clamp(0.5 - 0.5 * n.y, 0.0, 1.0)) * 255.0;
    v_world = world;
    v_n = n;
    if (u_pixel_lit != 0) {
        v_color = colour / 128.0;   // ambient only: the fragment shader adds the lights and clamps
        return;
    }
    for (int i = 0; i < u_lights; ++i) {
        vec3 d = u_light_pos[i] - world;
        float a = max(1.0 / dot(d, d) - u_light_inv_r2[i], 0.0);
        colour += u_light_col[i] * max(a * dot(n, d), 0.0);
    }
    for (int i = 0; i < u_directional_count; ++i)
        colour += u_directional_col[i] * max(dot(n, u_directional_dir[i]), 0.0);
    v_color = min(colour, vec3(255.0)) / 128.0;
}
)";

const char* kFragmentShader = R"(#version 330 core
in vec2 v_uv;
in vec3 v_color;
in vec3 v_world;
in vec3 v_n;
uniform sampler2D u_tex;
uniform int u_pixel_lit;
uniform int u_lights;
uniform vec3 u_light_pos[2];
uniform vec3 u_light_col[2];
uniform float u_light_inv_r2[2];
uniform int u_directional_count;
uniform vec3 u_directional_dir[2], u_directional_col[2];
uniform float u_alpha;      // TweakA (obj+0x106): fades and drone deaths drive it, 0x80 = 1.0
uniform int u_cutout;       // 1: alpha-to-coverage batch (opaque material drawn into a multisampled target)
out vec4 o_color;
void main() {
    vec4 c = texture(u_tex, v_uv);
    float alpha = c.a * u_alpha;
    if (u_cutout != 0) {
        // Alpha-to-coverage: the same 0.25 contour, one pixel wide, resolved by MSAA into a smooth edge.
        alpha = clamp((c.a - 0.25) / max(fwidth(c.a), 0.0001) + 0.5, 0.0, 1.0);
        if (alpha <= 0.0) discard;
    } else if (c.a < 0.25) discard;
    // No explicit clamp: a fixed-point target clamps before blending, PostFx's float target keeps the range.
    vec3 colour = v_color;
    if (u_pixel_lit != 0) {
        // The VU1 light equation of the vertex shader, per pixel with a renormalised normal: highlights
        // no longer slide along the mesh's edges and match the world's per-pixel lights.
        vec3 n = normalize(v_n) * (127.0 / 128.0);
        vec3 sum = colour * 128.0;
        for (int i = 0; i < u_lights; ++i) {
            vec3 d = u_light_pos[i] - v_world;
            float a = max(1.0 / dot(d, d) - u_light_inv_r2[i], 0.0);
            sum += u_light_col[i] * max(a * dot(n, d), 0.0);
        }
        for (int i = 0; i < u_directional_count; ++i)
            sum += u_directional_col[i] * max(dot(n, u_directional_dir[i]), 0.0);
        colour = min(sum, vec3(255.0)) / 128.0;
    }
    o_color = vec4(c.rgb * colour, alpha);
}
)";

}  // namespace

namespace {

GLenum blend_factor(BlendFactor f) {
    switch (f) {
        case BlendFactor::Zero: return GL_ZERO;
        case BlendFactor::One: return GL_ONE;
        case BlendFactor::SrcAlpha: return GL_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::ConstAlpha: return GL_CONSTANT_ALPHA;
    }
    return GL_ONE;
}

GLenum blend_equation(BlendOp op) {
    switch (op) {
        case BlendOp::Add: return GL_FUNC_ADD;
        case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
        case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
    }
    return GL_FUNC_ADD;
}

}  // namespace

void CharacterRenderer::upload(GpuMesh& mesh, std::vector<GpuVertex> verts) {
    glGenVertexArrays(1, &mesh.vao);
    glBindVertexArray(mesh.vao);
    glGenBuffers(1, &mesh.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(GpuVertex)), verts.data(), GL_DYNAMIC_DRAW);
    auto attr = [&](GLuint index, GLint size, GLenum type, std::size_t offset) {
        glEnableVertexAttribArray(index);
        glVertexAttribPointer(index, size, type, GL_FALSE, sizeof(GpuVertex), reinterpret_cast<void*>(offset));
    };
    attr(0, 3, GL_FLOAT, offsetof(GpuVertex, pos));
    attr(1, 3, GL_FLOAT, offsetof(GpuVertex, normal));
    attr(2, 2, GL_FLOAT, offsetof(GpuVertex, uv));
    attr(3, 1, GL_FLOAT, offsetof(GpuVertex, weight));
    attr(4, 4, GL_UNSIGNED_BYTE, offsetof(GpuVertex, bone));
    mesh.vertices = std::move(verts);
}

CharacterRenderer::CharacterRenderer(CharacterBank& bank) : bank_(bank) {
    program_ = compile_program(kVertexShader, kFragmentShader);
    u_mvp_ = glGetUniformLocation(program_, "u_mvp");
    u_bones_ = glGetUniformLocation(program_, "u_bones");
    u_bone_visible_ = glGetUniformLocation(program_, "u_bone_visible");
    u_lights_ = glGetUniformLocation(program_, "u_lights");
    u_world_ = glGetUniformLocation(program_, "u_world");
    u_tint_ = glGetUniformLocation(program_, "u_tint");
    u_directional_count_ = glGetUniformLocation(program_, "u_directional_count");
    u_ground_tint_ = glGetUniformLocation(program_, "u_ground_tint");
    u_alpha_ = glGetUniformLocation(program_, "u_alpha");
    u_cutout_ = glGetUniformLocation(program_, "u_cutout");
    u_pixel_lit_ = glGetUniformLocation(program_, "u_pixel_lit");
    u_env_ = glGetUniformLocation(program_, "u_env");
    u_cam_right_ = glGetUniformLocation(program_, "u_cam_right");
    u_cam_up_ = glGetUniformLocation(program_, "u_cam_up");
    for (int i = 0; i < 2; ++i) {
        const std::string n = "[" + std::to_string(i) + "]";
        u_light_pos_[i] = glGetUniformLocation(program_, ("u_light_pos" + n).c_str());
        u_light_col_[i] = glGetUniformLocation(program_, ("u_light_col" + n).c_str());
        u_light_inv_r2_[i] = glGetUniformLocation(program_, ("u_light_inv_r2" + n).c_str());
        u_directional_dir_[i] = glGetUniformLocation(program_, ("u_directional_dir" + n).c_str());
        u_directional_col_[i] = glGetUniformLocation(program_, ("u_directional_col" + n).c_str());
    }
    glUseProgram(program_);
    const std::array<GLfloat, kMaxBones> all_bones_visible = [] {
        std::array<GLfloat, kMaxBones> visible{};
        visible.fill(1.0f);
        return visible;
    }();
    glUniform1fv(u_bone_visible_, GLsizei(all_bones_visible.size()), all_bones_visible.data());
    std::uint32_t white = 0xFFFFFFFF;
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
}

GLuint CharacterRenderer::texture(std::size_t chunk, std::int32_t index) {
    const auto& textures = bank_.chunks().at(chunk).chunk.textures;
    if (index < 0 || std::size_t(index) >= textures.size()) return white_;
    auto key = std::pair{chunk, index};
    if (auto it = textures_.find(key); it != textures_.end()) return it->second;
    const Texture& t = textures[std::size_t(index)];
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(t.width), GLsizei(t.height), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 t.rgba.data());
    filter_bound_texture(true);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    textures_[key] = id;
    return id;
}

CharacterRenderer::GpuMesh& CharacterRenderer::skinned_mesh(ModelRef ref) {
    auto key = std::pair{ref.chunk, ref.model};
    if (auto it = skinned_.find(key); it != skinned_.end()) return it->second;
    GpuMesh& out = skinned_[key];
    const SkinnedMesh& mesh = bank_.skinned_mesh(ref);
    std::vector<GpuVertex> verts;
    for (const auto& b : mesh.batches) {
        Batch gb{texture(ref.chunk, b.texture), GLsizei(verts.size()), GLsizei(b.indices.size()), &b.material};
        for (auto i : b.indices) {
            const SkinnedVertex& v = b.vertices[i];
            GpuVertex g{{v.pos[0], v.pos[1], v.pos[2]}, {v.normal[0], v.normal[1], v.normal[2]}, {v.uv[0], v.uv[1]},
                        v.weight, {v.bone[0], v.bone[1], 0, 0}};
            verts.push_back(g);
            if (mesh.morph_targets) out.corner.push_back(&v);
        }
        if (gb.count) out.batches.push_back(gb);
    }
    if (mesh.morph_targets) out.morph_source = &mesh;
    // The skinned VU path uses the chain's authored ST regardless of the box flag.
    if (!verts.empty()) upload(out, std::move(verts));
    return out;
}

const CharacterRenderer::GpuMesh& CharacterRenderer::part_mesh(ModelRef ref, std::uint8_t bone) {
    auto key = std::tuple{ref.chunk, ref.model, bone};
    if (auto it = parts_.find(key); it != parts_.end()) return it->second;
    GpuMesh& out = parts_[key];
    const GfxMesh& mesh = bank_.static_mesh(ref);
    std::vector<GpuVertex> verts;
    for (const auto& b : mesh.batches) {
        Batch gb{texture(ref.chunk, b.texture), GLsizei(verts.size()), GLsizei(b.indices.size()), &b.material};
        for (auto i : b.indices) {
            const GfxVertex& v = b.vertices[i];
            float n[3] = {float(v.normal[0]), float(v.normal[1]), float(v.normal[2])};
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 0) for (float& c : n) c /= len;
            verts.push_back({{v.pos[0], v.pos[1], v.pos[2]}, {n[0], n[1], n[2]}, {v.uv[0], v.uv[1]}, 1.0f, {bone, bone, 0, 0}});
        }
        if (gb.count) out.batches.push_back(gb);
    }
    out.envmap = mesh.envmap;
    if (!verts.empty()) upload(out, std::move(verts));
    return out;
}

// SkinIt: bind-pose position + sum of weighted target deltas, re-uploaded when the selection changes.
void CharacterRenderer::apply_morph(GpuMesh& mesh, const MorphSelection& sel) {
    if (!mesh.morph_source || !mesh.vao) return;
    if (mesh.applied_valid && mesh.applied.count == sel.count &&
        std::equal(sel.target.begin(), sel.target.begin() + sel.count, mesh.applied.target.begin()) &&
        std::equal(sel.weight.begin(), sel.weight.begin() + sel.count, mesh.applied.weight.begin()))
        return;
    for (std::size_t i = 0; i < mesh.corner.size(); ++i) {
        const SkinnedVertex& v = *mesh.corner[i];
        if (v.morph < 0) continue;
        const auto d = morph_displacement(*mesh.morph_source, v, sel);
        for (int k = 0; k < 3; ++k) mesh.vertices[i].pos[k] = v.pos[k] + d[k];
    }
    glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(mesh.vertices.size() * sizeof(GpuVertex)), mesh.vertices.data());
    mesh.applied = sel;
    mesh.applied_valid = true;
}

void CharacterRenderer::draw_mesh(const GpuMesh& mesh, bool fade) {
    if (!mesh.vao) return;
    glBindVertexArray(mesh.vao);
    glUniform1f(u_env_, mesh.envmap ? 1.0f : 0.0f);
    glUniform1i(u_pixel_lit_, gl::enhanced_pass() ? 1 : 0);
    for (const auto& b : mesh.batches) {
        const Material& m = *b.material;
        glBindTexture(GL_TEXTURE_2D, b.texture);
        // Fades (TweakA < 0x80) force standard blending over the material's own mode, as the GS does: the
        // tweak alpha modulates every pixel including opaque ones.
        if (fade) {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        } else if (m.blend.enabled) {
            glEnable(GL_BLEND);
            glBlendEquation(blend_equation(m.blend.op));
            glBlendFuncSeparate(blend_factor(m.blend.src), blend_factor(m.blend.dst), GL_ONE, GL_ZERO);
            glBlendColor(0, 0, 0, m.blend.constant);
        } else {
            glDisable(GL_BLEND);
        }
        // Opaque materials only: a blended one already has soft edges, and coverage would quantise its alpha.
        const bool cutout = gl::alpha_to_coverage() && !fade && !m.blend.enabled && m.depth_write;
        glUniform1i(u_cutout_, cutout ? 1 : 0);
        if (cutout) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        glDepthMask(m.depth_write ? GL_TRUE : GL_FALSE);
        glDrawArrays(GL_TRIANGLES, b.first, b.count);
    }
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glUniform1i(u_cutout_, 0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

void CharacterRenderer::draw(const Camera& cam, float aspect, const SkinDef& skin, const Palette& palette,
                             const Mat4& model, unsigned sleeve, const std::vector<float>& facial,
                             const CharacterLighting& lighting, std::uint32_t hidden_part, std::uint32_t attached_hash,
                             const Mat4& attached_matrix, bool weapon_arm_only,
                             std::span<const CharacterAttachment> extra_attachments) {
    const Mat4 view_projection = mul(perspective(cam.fovy, aspect, 0.05f, 200.0f), cam.view());
    const Vec3 right = cam.right();
    const Vec3 up = cross(right, cam.forward());
    draw_projected(view_projection, right, up, skin, palette, model, sleeve, facial, lighting,
                   hidden_part, attached_hash, attached_matrix, weapon_arm_only, extra_attachments);
}

void CharacterRenderer::draw_projected(const Mat4& view_projection, const Vec3& right, const Vec3& raw_up,
                                       const SkinDef& skin, const Palette& palette, const Mat4& model,
                                       unsigned sleeve, const std::vector<float>& facial,
                                       const CharacterLighting& lighting, std::uint32_t hidden_part,
                                       std::uint32_t attached_hash, const Mat4& attached_matrix,
                                       bool weapon_arm_only, std::span<const CharacterAttachment> extra_attachments) {
    if (palette.skin.size() > std::size_t(kMaxBones)) throw std::runtime_error("skeleton exceeds the shader palette");
    const Mat4 mvp = mul(view_projection, model);
    glUseProgram(program_);
    glActiveTexture(GL_TEXTURE0);
    glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, mvp.data());
    glUniformMatrix4fv(u_world_, 1, GL_FALSE, model.data());
    glUniform1i(u_lights_, GLint(lighting.lights.count));
    const auto directional_count = std::min(lighting.directional.size(), u_directional_dir_.size());
    glUniform1i(u_directional_count_, GLint(directional_count));
    for (std::size_t i = 0; i < directional_count; ++i) {
        const auto& l = lighting.directional[i];
        glUniform3f(u_directional_dir_[i], l.direction[0], l.direction[1], l.direction[2]);
        glUniform3f(u_directional_col_[i], l.colour[0] * 255.0f, l.colour[1] * 255.0f, l.colour[2] * 255.0f);
    }
    glUniform3f(u_tint_, lighting.tint[0], lighting.tint[1], lighting.tint[2]);
    const Vec3 ground = lighting.ground_tint.value_or(lighting.tint);
    glUniform4f(u_ground_tint_, ground[0], ground[1], ground[2], lighting.ground_tint ? 1.0f : 0.0f);
    glUniform1f(u_alpha_, lighting.alpha);
    const bool fade = lighting.alpha < 1.0f;
    // Environment mapping (box 0 flags bit 0): the VU program builds ST from these uploads. FillMatrixChainRot
    // uploads viewer view-matrix rows 0/1 (unit camera axes: viewer_tag+0x120 is a matrix,
    // see MatrixBond2PS2_2 in PS2WorldViewVU1Kick2) scaled by 1/256 with a 0.5 bias, reproduced here verbatim:
    // the sweep is tiny on purpose, pinning each surface near its texture's centre texel (matte finish).
    const float up_len = std::sqrt(dot(raw_up, raw_up));
    glUniform3f(u_cam_right_, right[0] / 256.0f, right[1] / 256.0f, right[2] / 256.0f);
    glUniform3f(u_cam_up_, raw_up[0] / up_len / 256.0f, raw_up[1] / up_len / 256.0f, raw_up[2] / up_len / 256.0f);
    for (unsigned i = 0; i < lighting.lights.count; ++i) {
        const MapLight& l = lighting.lights.light[i];
        glUniform3f(u_light_pos_[i], l.position[0], l.position[1], l.position[2]);
        glUniform3f(u_light_col_[i], l.color[0] * 255.0f, l.color[1] * 255.0f, l.color[2] * 255.0f);
        glUniform1f(u_light_inv_r2_[i], 1.0f / (l.radius * l.radius));
    }

    glUniformMatrix4fv(u_bones_, GLsizei(palette.skin.size()), GL_FALSE, palette.skin[0].data());
    const MorphSelection morph = select_morph_weights(facial);
    auto root_branch = [&](int bone) {
        if (bone < 0 || std::size_t(bone) >= skin.parent.size()) return -1;
        while (std::size_t(bone) < skin.parent.size()) {
            const int parent = skin.bone_parent(std::size_t(bone));
            if (parent == 0x7F) return -1;
            if (parent == 0) break;
            bone = parent;
        }
        return bone;
    };
    int hand_branch = -1;
    if (weapon_arm_only) {
        std::array<GLfloat, kMaxBones> visible{};
        visible.fill(1.0f);
        for (const MeshRef& part : skin.parts) {
            if (part.hash == 0xFFFFFFFFu) continue;
            hand_branch = root_branch(part.bone);
            if (hand_branch >= 0) break;
        }
        // Unarmed rigs have no rigid weapon part to identify the hand branch; their right-hand arm is the last
        // direct child of the skeleton root (the paired branch is the earlier child).
        if (hand_branch < 0) {
            for (std::size_t i = 0; i < skin.parent.size() && i < visible.size(); ++i)
                if (skin.bone_parent(i) == 0) hand_branch = int(i);
        }
        if (hand_branch >= 0) {
            for (std::size_t i = 0; i < skin.parent.size() && i < visible.size(); ++i) {
                const int branch = root_branch(int(i));
                if (branch >= 0 && branch != hand_branch) visible[i] = 0.0f;
            }
            glUniform1fv(u_bone_visible_, GLsizei(visible.size()), visible.data());
        }
    }
    for (const auto& ref : skin.skinned)
        if (auto m = bank_.find_model(bank_.resolve_skinned(ref, sleeve))) {
            GpuMesh& mesh = skinned_mesh(*m);
            apply_morph(mesh, morph);
            draw_mesh(mesh, fade);
        }
    if (weapon_arm_only) {
        const std::array<GLfloat, kMaxBones> all_visible = [] {
            std::array<GLfloat, kMaxBones> visible{};
            visible.fill(1.0f);
            return visible;
        }();
        glUniform1fv(u_bone_visible_, GLsizei(all_visible.size()), all_visible.data());
    }

    // Rigid parts are modelled in their bone's space and ride its world matrix.
    glUniformMatrix4fv(u_bones_, GLsizei(palette.world.size()), GL_FALSE, palette.world[0].data());
    for (const auto& ref : skin.parts) {
        if (ref.hash == 0xFFFFFFFFu || ref.hash == hidden_part) continue;
        if (weapon_arm_only && hand_branch >= 0 && root_branch(ref.bone) != hand_branch) continue;
        if (auto m = bank_.find_model(ref.hash)) draw_mesh(part_mesh(*m, ref.bone), fade);
    }
    // Attached datum models use one bone matrix and share the host's lighting.
    const auto draw_attachment = [&](std::uint32_t hash, const Mat4& transform) {
        if (auto m = bank_.find_model(hash)) {
            glUniformMatrix4fv(u_bones_, 1, GL_FALSE, transform.data());
            draw_mesh(part_mesh(*m, 0), fade);
        }
    };
    if (attached_hash != 0) draw_attachment(attached_hash, attached_matrix);
    for (const auto& part : extra_attachments) draw_attachment(part.hash, part.transform);
}

void CharacterRenderer::bounds(const SkinDef& skin, unsigned sleeve, Vec3& lo, Vec3& hi) {
    lo = {1e9f, 1e9f, 1e9f};
    hi = {-1e9f, -1e9f, -1e9f};
    auto grow = [&](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], a[k]);
            hi[k] = std::max(hi[k], b[k]);
        }
    };
    for (const auto& ref : skin.skinned)
        if (auto m = bank_.find_model(bank_.resolve_skinned(ref, sleeve))) {
            const SkinnedMesh& mesh = bank_.skinned_mesh(*m);
            grow(mesh.bbox_min, mesh.bbox_max);
        }
    // Rigid parts: their boxes corner by corner through the bind-pose bone matrices.
    const Palette bind = bind_palette(skin, *bank_.skeleton(skin.skeleton));
    for (const auto& ref : skin.parts) {
        if (ref.hash == 0xFFFFFFFFu) continue;
        auto m = bank_.find_model(ref.hash);
        if (!m) continue;
        const GfxMesh& mesh = bank_.static_mesh(*m);
        if (mesh.batches.empty()) continue;
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 c{corner & 1 ? mesh.bbox_max[0] : mesh.bbox_min[0], corner & 2 ? mesh.bbox_max[1] : mesh.bbox_min[1],
                         corner & 4 ? mesh.bbox_max[2] : mesh.bbox_min[2]};
            const Vec3 w = transform_point(bind.world.at(ref.bone), c);
            grow({w[0], w[1], w[2]}, {w[0], w[1], w[2]});
        }
    }
    if (lo[0] > hi[0]) {
        lo = {-1, -1, -1};
        hi = {1, 1, 1};
    }
}

}  // namespace nf
