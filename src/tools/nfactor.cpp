// nfactor: test tool for the driving game's skinned character models (src/assets/eagl_model.hpp) and their
// renderer (src/driving/actor_render.hpp). Reads DRIVING/MIS3.VIV of <gamedir>.
//   nfactor <gamedir> <model> <bank> <clip> <frame> <out.bmp> [options]
//       four orthographic views (front, side, back, top) of the posed, textured figure, drawn by ActorRenderer
//       in a hidden window
//   nfactor <gamedir> obj <model> <bank> <clip> <frame> <out.obj> [options]
//       the CPU-skinned vertices (metres), with texture coordinates, normals and faces
//   nfactor <gamedir> info <model>
//       counts, skeleton and texture files of a model
// <model> is a file name under data\actors\models without extension (h_snow1), <clip> an S_ name, an index, or
// "bind" for the bind pose. Options: --actor=<character string> (e.g. 1.p_fjack.b_fjackb.100; default: guessed
// from the model name), --cull (draw with back-face culling, to show what the winding fix leaves).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

#include "assets/big_archive.hpp"
#include "assets/eagl_anim.hpp"
#include "assets/eagl_model.hpp"
#include "assets/carp_file.hpp"
#include "driving/actor_render.hpp"
#include "driving/track_model.hpp"
#include "render/window.hpp"

using namespace nf;

namespace {

std::vector<std::uint8_t> read_member(BigArchive& archive, const std::string& path) {
    const BigEntry* entry = archive.find(path);
    if (!entry) throw FormatError("MIS3.VIV has no " + path);
    return archive.read(*entry);
}

struct Options {
    std::string actor;
    std::string weapon;   // `data\\actors\\weapons\\<name>.crp`, shown on the RWeapon bone (untextured)
    bool cull = false;
};

// A model with everything needed to pose it.
struct Actor {
    EaglModel model;
    EaglActorDesc desc;
    EaglSkeleton skeleton;
    int skeleton_number = -1;
    std::vector<Mat4> skin;
};

Actor load_actor(BigArchive& archive, const std::string& model_name, const Options& options) {
    Actor a;
    const std::string base = "data\\actors\\models\\" + model_name;
    a.model = EaglModel::load(read_member(archive, base + ".dat"), read_member(archive, base + ".rel"));
    a.desc = guess_actor(model_name, archive);
    if (!options.actor.empty()) {
        const auto parsed = parse_actor_string(options.actor);
        if (!parsed) throw FormatError("malformed character string " + options.actor);
        a.desc = *parsed;
    }
    auto skeleton = load_skeleton_for(archive, a.model, a.desc.skeleton, &a.skeleton_number);
    if (!skeleton) throw FormatError("no skeleton with the checksum of " + model_name);
    a.skeleton = std::move(*skeleton);
    if (const int hand = a.skeleton.find_bone("RWeapon"); !options.weapon.empty() && hand >= 0) {
        // The weapon as one more mesh, rigid on the hand's weapon bone: its vertices are taken to be in
        // that bone's own space, so they are moved to model space through the bone's bind matrix.
        const auto bytes = read_member(archive, "data\\actors\\weapons\\" + options.weapon + ".crp");
        const CarpFile carp(bytes);
        const auto parts = driving::build_vehicle_parts(carp, carp.load_elf(), true);
        std::vector<Mat4> bind(a.skeleton.bones.size());
        eagl_model_matrices(a.skeleton, EaglPose(a.skeleton), bind);
        EaglMesh gun;
        if (!parts.empty())
            for (const auto& batch : parts.front().mesh.batches) {
                const auto first = std::uint16_t(gun.vertices.size());
                for (const auto& v : batch.vertices) {
                    EaglVertex out;
                    out.position = transform_point(bind[std::size_t(hand)], {v.pos[0], v.pos[1], v.pos[2]});
                    out.normal = {0, 1, 0};
                    out.bone = {std::uint8_t(hand), 0, 0};
                    out.weight = {1, 0, 0};
                    gun.vertices.push_back(out);
                }
                for (const auto index : batch.indices) gun.indices.push_back(std::uint16_t(first + index));
            }
        a.model.meshes.push_back(std::move(gun));
    }
    return a;
}

void pose_actor(BigArchive& archive, Actor& a, const std::string& bank_name, const std::string& which, float frame) {
    EaglPose pose(a.skeleton);
    if (which != "bind") {
        const std::string base = "data\\actors\\anims\\" + bank_name;
        const EaglBank bank = EaglBank::load(read_member(archive, base + ".dat"), read_member(archive, base + ".rel"));
        const EaglClip* clip = bank.find(which);
        if (!clip && !which.empty() &&
            std::all_of(which.begin(), which.end(), [](unsigned char c) { return std::isdigit(c); })) {
            const std::size_t index = std::strtoul(which.c_str(), nullptr, 10);
            if (index < bank.clips.size()) clip = &bank.clips[index];
        }
        if (!clip) throw FormatError("bank " + bank_name + " has no clip " + which);
        if (clip->target_checksum != (a.skeleton.checksum & 0xFFFF))
            std::fprintf(stderr, "warning: %s was made for another rig (checksum %04x, skeleton %04x)\n",
                         clip->name.c_str(), unsigned(clip->target_checksum), unsigned(a.skeleton.checksum & 0xFFFF));
        sample(*clip, frame, pose);
        // The delta-coded keys are unit only to about 3e-4 and sample() hands a key out as stored when the frame
        // sits exactly on it; quat_trans_to_mat wants unit quaternions (the reference exporter renormalises too).
        for (Quat& q : pose.rotation) {
            const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            if (len > 0) q = {q.x / len, q.y / len, q.z / len, q.w / len};
        }
    }
    std::vector<Mat4> model(a.skeleton.bones.size());
    a.skin.resize(model.size());
    eagl_model_matrices(a.skeleton, pose, model);
    eagl_skin_matrices(a.skeleton, model, a.skin);
}

struct Skinned {
    std::vector<std::vector<Vec3>> positions, normals;  // per mesh
    Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
};

Skinned skin_actor(const Actor& a) {
    Skinned s;
    for (const EaglMesh& mesh : a.model.meshes) {
        s.positions.emplace_back(mesh.vertices.size());
        s.normals.emplace_back(mesh.vertices.size());
        eagl_skin_mesh(mesh, a.skin, s.positions.back(), s.normals.back());
        for (const Vec3& p : s.positions.back())
            for (std::size_t c = 0; c < 3; ++c) s.lo[c] = std::min(s.lo[c], p[c]), s.hi[c] = std::max(s.hi[c], p[c]);
    }
    return s;
}

int cmd_info(BigArchive& archive, const std::string& model_name, const Options& options) {
    const Actor a = load_actor(archive, model_name, options);
    const EaglModel& m = a.model;
    std::printf("%s: %u packets, %zu vertices, %zu triangles (%u against their normals), %u bones used\n",
                m.name.c_str(), m.packets, m.vertex_count(), m.triangle_count(), m.misoriented_triangles, m.bone_count);
    std::printf("bbox %.4f %.4f %.4f .. %.4f %.4f %.4f m\n", double(m.bbox_min[0]), double(m.bbox_min[1]),
                double(m.bbox_min[2]), double(m.bbox_max[0]), double(m.bbox_max[1]), double(m.bbox_max[2]));
    std::printf("skeleton checksum %04x -> %dskel.o (%zu bones)\n", unsigned(m.skeleton_checksum), a.skeleton_number,
                a.skeleton.bones.size());
    const auto textures = load_actor_textures(archive, m, a.desc);
    for (std::size_t i = 0; i < m.meshes.size(); ++i)
        std::printf("mesh %zu: %-16s slot %s  %zu vertices %zu triangles  texture %s %ux%u\n", i,
                    m.meshes[i].texture.c_str(), m.meshes[i].slot.c_str(), m.meshes[i].vertices.size(),
                    m.meshes[i].indices.size() / 3, textures[i].file.empty() ? "-" : textures[i].file.c_str(),
                    textures[i].width, textures[i].height);
    return 0;
}

int cmd_obj(const Actor& a, const std::string& out_path) {
    const Skinned s = skin_actor(a);
    std::FILE* f = std::fopen(out_path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "cannot write %s\n", out_path.c_str());
        return 1;
    }
    for (const auto& mesh : s.positions)
        for (const Vec3& p : mesh) std::fprintf(f, "v %.6f %.6f %.6f\n", double(p[0]), double(p[1]), double(p[2]));
    for (const EaglMesh& mesh : a.model.meshes)
        for (const EaglVertex& v : mesh.vertices) std::fprintf(f, "vt %.5f %.5f\n", double(v.uv[0]), double(1 - v.uv[1]));
    for (const auto& mesh : s.normals)
        for (const Vec3& n : mesh) std::fprintf(f, "vn %.4f %.4f %.4f\n", double(n[0]), double(n[1]), double(n[2]));
    std::size_t base = 1;
    for (const EaglMesh& mesh : a.model.meshes) {
        std::fprintf(f, "usemtl %s\n", mesh.texture.c_str());
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const std::size_t t[3] = {base + mesh.indices[i], base + mesh.indices[i + 1], base + mesh.indices[i + 2]};
            std::fprintf(f, "f %zu/%zu/%zu %zu/%zu/%zu %zu/%zu/%zu\n", t[0], t[0], t[0], t[1], t[1], t[1], t[2], t[2],
                         t[2]);
        }
        base += mesh.vertices.size();
    }
    std::fclose(f);
    std::printf("%s: %zu vertices, %zu triangles, bbox %.4f %.4f %.4f .. %.4f %.4f %.4f m\n", out_path.c_str(),
                a.model.vertex_count(), a.model.triangle_count(), double(s.lo[0]), double(s.lo[1]), double(s.lo[2]),
                double(s.hi[0]), double(s.hi[1]), double(s.hi[2]));
    return 0;
}

int cmd_render(BigArchive& archive, const Actor& a, const std::string& out_path, const Options& options) {
    const Skinned s = skin_actor(a);  // only for the framing
    const float scale = a.desc.scale > 0 ? a.desc.scale : 1.0f;
    const Vec3 centre = (s.lo + s.hi) * (0.5f * scale);
    const float extent = std::max({s.hi[0] - s.lo[0], s.hi[1] - s.lo[1], s.hi[2] - s.lo[2]}) * scale * 1.08f;

    constexpr int kView = 420;
    Window window("nfactor", 4 * kView, kView, true);
    int width = 0, height = 0;
    window.begin_frame(width, height);
    {
        driving::ActorRenderer renderer;
        renderer.cull_backfaces = options.cull;
        const auto handle = renderer.upload(a.model, load_actor_textures(archive, a.model, a.desc));
        const Mat4 world = driving::actor_world_matrix({0, 0, 0}, 0, scale);

        glClearColor(40 / 255.0f, 44 / 255.0f, 52 / 255.0f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        // Screen right, screen up and toward-the-camera axes of each view (all right-handed).
        struct View {
            Vec3 right, up, back;
        };
        const View views[4] = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},     // front: camera at +Z
                               {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},    // side: camera at +X
                               {{-1, 0, 0}, {0, 1, 0}, {0, 0, -1}},   // back: camera at -Z
                               {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}};   // top: camera above, the figure's front down
        for (int i = 0; i < 4; ++i) {
            const View& v = views[i];
            const float k = 2.0f / extent, kz = -1.0f / extent;
            const Mat4 view_projection = {v.right[0] * k, v.up[0] * k, v.back[0] * kz, 0,
                                          v.right[1] * k, v.up[1] * k, v.back[1] * kz, 0,
                                          v.right[2] * k, v.up[2] * k, v.back[2] * kz, 0,
                                          -dot(v.right, centre) * k, -dot(v.up, centre) * k, -dot(v.back, centre) * kz, 1};
            driving::ActorLight light;
            light.ambient = {0.66f, 0.66f, 0.66f};
            light.colour = {0.34f, 0.34f, 0.34f};
            light.direction = v.right * 0.35f + v.up * 0.5f + v.back * 0.8f;
            glViewport(i * width / 4, 0, width / 4, height);
            renderer.draw(handle, a.skin, world, view_projection, light);
        }
        glViewport(0, 0, width, height);
    }
    if (!window.save_bmp(out_path)) {
        std::fprintf(stderr, "cannot write %s: %s\n", out_path.c_str(), SDL_GetError());
        return 1;
    }
    std::printf("%s: %dx%d, %s on %dskel.o, GL %s\n", out_path.c_str(), width, height, a.model.name.c_str(),
                a.skeleton_number, reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cull") options.cull = true;
        else if (arg.starts_with("--actor=")) options.actor = arg.substr(8);
        else if (arg.starts_with("--weapon=")) options.weapon = arg.substr(9);
        else args.push_back(arg);
    }
    const bool info = args.size() == 3 && args[1] == "info";
    const bool obj = args.size() == 7 && args[1] == "obj";
    if (!info && !obj && args.size() != 6) {
        std::fprintf(stderr,
                     "usage: nfactor <gamedir> <model> <bank> <clip> <frame> <out.bmp> [--actor=<string>] [--weapon=<name>] [--cull]\n"
                     "       nfactor <gamedir> obj <model> <bank> <clip> <frame> <out.obj> [--actor=<string>]\n"
                     "       nfactor <gamedir> info <model>\n");
        return 2;
    }
    try {
        BigArchive archive(std::filesystem::path(args[0]) / "DRIVING" / "MIS3.VIV");
        if (info) return cmd_info(archive, args[2], options);
        const std::size_t first = obj ? 2 : 1;
        Actor actor = load_actor(archive, args[first], options);
        pose_actor(archive, actor, args[first + 1], args[first + 2], std::strtof(args[first + 3].c_str(), nullptr));
        return obj ? cmd_obj(actor, args[first + 4]) : cmd_render(archive, actor, args[first + 4], options);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "nfactor: %s\n", e.what());
        return 1;
    }
}
