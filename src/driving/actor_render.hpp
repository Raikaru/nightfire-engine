#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "assets/eagl_model.hpp"
#include "core/math.hpp"
#include "render/gl.hpp"

namespace nf::driving {

// Light on a character: colour = texture x (ambient + colour x max(0, normal . direction)).
struct ActorLight {
    Vec3 ambient{0.55f, 0.55f, 0.55f};
    Vec3 direction{0.3f, 0.8f, 0.5f};  // world space, pointing from the surface toward the light; any length
    Vec3 colour{0.45f, 0.45f, 0.45f};
};

// World matrix of a character standing at `position` (where the actor origin goes; the clip's root translation
// lifts the pelvis from there), turned so that it faces (sin yaw, 0, cos yaw), at `scale` (1 = 100 %). The model
// itself faces +Z with Y up, so this is T(position) x RotY(yaw) x S(scale).
Mat4 actor_world_matrix(const Vec3& position, float yaw, float scale = 1.0f);

// Draws skinned EaglModels. Skinning runs on the GPU: every vertex carries three bone indices and weights and
// the vertex shader blends `skin[bone] x position` from a uniform array of bone matrices, so a model is uploaded
// once and never touched again. Needs a current OpenGL 3.3 context from construction to destruction.
class ActorRenderer {
public:
    static constexpr std::size_t kMaxBones = 64;  // the MIS3 rigs have at most 34 (model palette) bones

    ActorRenderer();
    ~ActorRenderer();
    ActorRenderer(const ActorRenderer&) = delete;
    ActorRenderer& operator=(const ActorRenderer&) = delete;

    struct Handle {
        std::size_t id;
    };
    // `textures` holds one entry per mesh of `model` (load_actor_textures); a missing entry or one without
    // pixels draws white. Throws std::runtime_error if the model uses more than kMaxBones bones.
    Handle upload(const EaglModel& model, std::span<const EaglTexture> textures);

    // `skin`: eagl_skin_matrices output for the model's skeleton (at least EaglModel::bone_count elements; metres).
    // `world`: model space (metres, Y up, facing +Z) to world, e.g. actor_world_matrix; may carry a uniform scale.
    // `view_projection`: world to clip space.
    // Draws depth-tested and opaque; leaves GL_DEPTH_TEST enabled, GL_BLEND and GL_CULL_FACE disabled.
    void draw(Handle model, std::span<const Mat4> skin, const Mat4& world, const Mat4& view_projection,
              const ActorLight& light = {}) const;

    // Off by default: the strip winding is reconstructed from the normals and a few triangles stay reversed
    // (EaglModel::misoriented_triangles). When on, front faces are counter-clockwise, which is right for a
    // view-projection that keeps the handedness of the world; a mirroring one (drive_view_matrix) needs
    // `mirrored_view` set as well.
    bool cull_backfaces = false;
    bool mirrored_view = false;

private:
    struct GpuMesh {
        GLuint vao = 0, vbo = 0, ebo = 0, texture = 0;
        GLsizei count = 0;
    };
    struct GpuModel {
        std::vector<GpuMesh> meshes;
        std::size_t bones = 0;
    };

    std::vector<GpuModel> models_;
    GLuint program_ = 0, white_ = 0;
    GLint u_bones_ = -1, u_world_ = -1, u_view_projection_ = -1, u_ambient_ = -1, u_light_dir_ = -1,
          u_light_colour_ = -1;
};

}  // namespace nf::driving
