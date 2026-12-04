#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "assets/big_archive.hpp"
#include "assets/eagl_anim.hpp"
#include "assets/reader.hpp"
#include "core/math.hpp"

namespace nf {

// Skinned character models of the driving game (EAGL Model objects in "linked geometry" mode,
// `data\actors\models\<name><lod>.dat` + `.rel` inside DRIVING/MIS*.VIV), the companion of eagl_anim.hpp.
//
// Conventions
//   - Units: the file stores bind-pose positions in rig units (decimetres). They are multiplied by 0.1 at load,
//     so EaglVertex::position is in metres at character scale 100 %, the same unit as every translation of
//     eagl_anim.hpp. A skinning matrix from eagl_skin_matrices therefore applies to it directly.
//   - Axes: the model's own = the skeleton's bind space: Y up, the character faces +Z, its right hand is at -X
//     (a right-handed frame). The origin is the root bone (pelvis) in the bind pose.
//   - Matrices: nf::Mat4, column vectors (v' = M v), as eagl_anim.hpp.
//   - UV: u, v = s16 / 4096 with v = 0 on the top image row (the row order of SshImage::rgba); textures repeat.
//   - Winding: counter-clockwise seen from outside in the model's right-handed frame. The file does not mark
//     which way a strip starts, so every strip is oriented at load by a vote of its triangles against the stored
//     vertex normals. A handful of triangles (fingers, 0..2 mixed strips per model) still disagree with their
//     normals: EaglModel::misoriented_triangles counts them. Draw two-sided unless that is acceptable.

struct EaglVertex {
    Vec3 position{};                     // bind pose, model space, metres
    Vec3 normal{};                       // bind pose, unit length
    std::array<float, 2> uv{};
    std::array<std::uint8_t, 3> bone{};  // skeleton bone indices (already resolved through the packet palette)
    std::array<float, 3> weight{};       // sum 1; unused influences have weight 0 and bone 0
};

// A run of consecutive packets that share one texture.
struct EaglMesh {
    std::string texture;                 // TAR symbol name, e.g. "tar_hhhh_5545"; empty if the packet names none
    std::string slot;                    // "hhhh" head, "tttt" torso, "bbbb" whole body; empty if unknown
    std::vector<EaglVertex> vertices;
    std::vector<std::uint16_t> indices;  // triangle list
};

struct EaglModel {
    std::string name;                    // from `__Model:::<name>`, e.g. "h_snow1"
    std::uint32_t skeleton_checksum = 0; // Model+0xd8: low 16 bits of the EaglSkeleton::checksum it was built for
    std::uint32_t bone_count = 0;        // highest bone index used + 1
    Vec3 bbox_min{}, bbox_max{};         // bind pose, metres (Model+0x6c / +0x7c)
    std::vector<EaglMesh> meshes;        // draw-list order
    std::uint32_t packets = 0;           // geometry packets decoded
    std::uint32_t misoriented_triangles = 0;  // see "Winding" above

    std::size_t vertex_count() const;
    std::size_t triangle_count() const;

    // The two archive members of a model. Throws FormatError on anything it does not understand.
    static EaglModel load(Bytes dat, Bytes rel);
};

// CPU skinning of one mesh: out = sum(weight x (skin[bone] x vertex)). `skin` comes from eagl_skin_matrices and
// needs at least EaglModel::bone_count elements; `positions` (metres) and `normals` (not renormalised; pass an
// empty span to skip them) need mesh.vertices.size() elements.
void eagl_skin_mesh(const EaglMesh& mesh, std::span<const Mat4> skin, std::span<Vec3> positions,
                    std::span<Vec3> normals = {});

// --- Which skeleton and which textures belong to a model -------------------------------------------------
//
// The game names a character with a string such as "2.h_snow.h_snow.t_snow.100" (skeleton number, model name
// without the LOD digit, head texture, torso texture, scale in percent) or "1.p_fjack.b_fjacka.100" (one body
// texture). The model file itself only carries the skeleton checksum and the texture slot names.
struct EaglActorDesc {
    int skeleton = -1;                   // `<n>skel.o`; -1 = unknown, choose by checksum
    std::string model;                   // without the LOD digit
    std::string head, torso, body;       // texture file names without directory and extension; empty if unused
    float scale = 1.0f;                  // 1 = 100 %

    // Texture file of a mesh slot ("hhhh" -> head, "tttt" -> torso, "bbbb" -> body); empty if none.
    const std::string& texture_for(std::string_view slot) const;
};

// Parses a character string; nullopt if it has neither 4 nor 5 dot-separated fields or the numbers are malformed.
std::optional<EaglActorDesc> parse_actor_string(std::string_view text);

// For callers that have no character string: derives the texture files from the model name and the files present
// under `data\actors\textures\` (h_<x> + t_<x> for `h_` / `c_` models, b_<x> for the others, falling back to the
// closest existing name: p_fjack -> b_fjacka, h_snowt -> t_snow, c_bond -> t_bondt). `skeleton` is left at -1
// except for `p_f...` models, which get 1: the male and female guest rigs (0 and 1) have the same checksum and
// only the character string tells them apart.
EaglActorDesc guess_actor(std::string_view model_name, const BigArchive& archive);

// Index into `skeletons` of the rig for a model: `preferred` (the character string's number) if that skeleton has
// the model's checksum and enough bones, else the first that does. -1 if none fits. Skeletons 2 and 3 share a
// checksum, as do 0 and 1.
int pick_skeleton(std::span<const EaglSkeleton> skeletons, const EaglModel& model, int preferred = -1);

// Reads `data\actors\skeleton\<n>skel.o` for n = 0.. from `archive` and returns the one pick_skeleton chooses
// (its number in `number` if given); nullopt if none fits.
std::optional<EaglSkeleton> load_skeleton_for(BigArchive& archive, const EaglModel& model, int preferred = -1,
                                              int* number = nullptr);

struct EaglTexture {
    std::string file;                    // e.g. "h_snow"; empty if the mesh has no texture
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint32_t> rgba;     // top row first, R in the low byte; empty if the file is missing
};

// One texture per mesh of `model` (same order): the single image of `data\actors\textures\<file>.ssh`, where the
// file is `desc.texture_for(mesh.slot)`. A missing file gives an entry with empty `rgba`.
std::vector<EaglTexture> load_actor_textures(BigArchive& archive, const EaglModel& model, const EaglActorDesc& desc);

}  // namespace nf
