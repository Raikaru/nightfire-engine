// nfeagl: test tool for the driving game's character animation reader (src/assets/eagl_anim.hpp).
//   nfeagl <gamedir> list <bank>                  clips of a bank: index, name, frames, events
//   nfeagl <gamedir> dump <bank> <clip> <frame>   local rotation / translation of every driven bone
//   nfeagl <gamedir> skel <n>                     bones of data\actors\skeleton\<n>skel.o
//   nfeagl <gamedir> check                        decode and sample every clip of every bank of MIS3.VIV
// <clip> is an index or an S_ name. Translations are printed in metres (rig units x 0.1).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <vector>

#include "assets/big_archive.hpp"
#include "assets/eagl_anim.hpp"

using namespace nf;

namespace {

std::vector<std::uint8_t> read_member(BigArchive& archive, const std::string& path) {
    const BigEntry* entry = archive.find(path);
    if (!entry) throw FormatError("MIS3.VIV has no " + path);
    return archive.read(*entry);
}

EaglBank load_bank(BigArchive& archive, const std::string& name) {
    const std::string base = "data\\actors\\anims\\" + name;
    const auto dat = read_member(archive, base + ".dat"), rel = read_member(archive, base + ".rel");
    return EaglBank::load(dat, rel);
}

std::vector<EaglSkeleton> load_skeletons(BigArchive& archive) {
    std::vector<EaglSkeleton> out;
    for (int n = 0; n < 16; ++n) {
        const std::string path = "data\\actors\\skeleton\\" + std::to_string(n) + "skel.o";
        if (!archive.find(path)) break;
        out.push_back(EaglSkeleton::load(read_member(archive, path)));
    }
    return out;
}

std::uint32_t bones_driven(const EaglClip& clip) {
    std::uint32_t n = 0;
    for (const auto& ch : clip.quat_channels)
        for (const auto b : ch.bones) n = std::max<std::uint32_t>(n, b + 1u);
    for (const auto& ch : clip.float_channels)
        for (const auto& t : ch.targets) n = std::max<std::uint32_t>(n, t.bone + 1u);
    for (const auto& c : clip.constants) n = std::max<std::uint32_t>(n, c.target.bone + 1u);
    return n;
}

// The skeleton a clip was made for (by target checksum); a nameless identity rig when MIS3 has none.
EaglSkeleton skeleton_for(const std::vector<EaglSkeleton>& skeletons, const EaglClip& clip, bool* found = nullptr) {
    for (const EaglSkeleton& s : skeletons)
        if ((s.checksum & 0xFFFF) == clip.target_checksum && s.bones.size() >= bones_driven(clip)) {
            if (found) *found = true;
            return s;
        }
    if (found) *found = false;
    EaglSkeleton s;
    s.bones.resize(bones_driven(clip));
    for (std::size_t i = 1; i < s.bones.size(); ++i) s.bones[i].parent = 0;
    return s;
}

float unit_error(const Quat& q) { return std::fabs(std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w) - 1.0f); }

int cmd_list(BigArchive& archive, const std::string& bank_name) {
    const EaglBank bank = load_bank(archive, bank_name);
    std::printf("bank %s: %zu clips\n", bank.name.c_str(), bank.clips.size());
    for (std::size_t i = 0; i < bank.clips.size(); ++i) {
        const EaglClip& c = bank.clips[i];
        std::printf("%3zu %-30s frames %-4u", i, c.name.c_str(), unsigned(c.frames));
        for (const EaglEvent& e : c.events) std::printf(" %s@%g", e.name.c_str(), double(e.frame));
        std::printf("\n");
    }
    return 0;
}

int cmd_dump(BigArchive& archive, const std::string& bank_name, const std::string& which, float frame) {
    const EaglBank bank = load_bank(archive, bank_name);
    const EaglClip* clip = bank.find(which);
    if (!clip && !which.empty() && std::all_of(which.begin(), which.end(), [](unsigned char c) { return std::isdigit(c); })) {
        const std::size_t index = std::strtoul(which.c_str(), nullptr, 10);
        if (index < bank.clips.size()) clip = &bank.clips[index];
    }
    if (!clip) {
        std::fprintf(stderr, "bank %s has no clip %s\n", bank_name.c_str(), which.c_str());
        return 1;
    }
    bool found = false;
    const EaglSkeleton skeleton = skeleton_for(load_skeletons(archive), *clip, &found);
    EaglPose pose(skeleton);
    sample(*clip, frame, pose);

    std::vector<std::uint8_t> driven(skeleton.bones.size(), 0);  // 1 = rotation, 2 = translation
    for (const auto& ch : clip->quat_channels)
        for (const auto b : ch.bones) driven[b] |= 1;
    for (const auto& ch : clip->float_channels)
        for (const auto& t : ch.targets) driven[t.bone] |= 2;
    for (const auto& c : clip->constants) driven[c.target.bone] |= 2;

    std::printf("%s frame %g of %u (checksum %04x, %s)\n", clip->name.c_str(), double(frame), unsigned(clip->frames),
                unsigned(clip->target_checksum), found ? "skeleton found" : "no matching skeleton: identity rig");
    for (std::size_t i = 0; i < driven.size(); ++i) {
        if (!driven[i]) continue;
        const Quat& q = pose.rotation[i];
        const Vec3& t = pose.translation[i];
        std::printf("%2zu %-10s %c%c q %.6f %.6f %.6f %.6f t %.6f %.6f %.6f\n", i, skeleton.bones[i].name.c_str(),
                    (driven[i] & 1) ? 'R' : '-', (driven[i] & 2) ? 'T' : '-', double(q.x), double(q.y), double(q.z),
                    double(q.w), double(t[0]), double(t[1]), double(t[2]));
    }
    return 0;
}

// Largest element of |bind model matrix x inverse bind - identity| over all bones.
float bind_error(const EaglSkeleton& s) {
    const EaglPose pose(s);
    std::vector<Mat4> model(s.bones.size()), skin(s.bones.size());
    eagl_model_matrices(s, pose, model);
    eagl_skin_matrices(s, model, skin);
    const Mat4 id = identity();
    float worst = 0;
    for (const Mat4& m : skin)
        for (std::size_t k = 0; k < 16; ++k) worst = std::max(worst, std::fabs(m[k] - id[k]));
    return worst;
}

int cmd_skel(BigArchive& archive, const std::string& n) {
    const EaglSkeleton s = EaglSkeleton::load(read_member(archive, "data\\actors\\skeleton\\" + n + "skel.o"));
    std::printf("skeleton %s: checksum %08x, %zu bones, bind x inverse bind error %.2g\n", n.c_str(), s.checksum,
                s.bones.size(), double(bind_error(s)));
    for (std::size_t i = 0; i < s.bones.size(); ++i) {
        const EaglBone& b = s.bones[i];
        std::printf("%2zu %-10s parent %2d mirror %2d q %.4f %.4f %.4f %.4f t %.4f %.4f %.4f scale %.3f %.3f %.3f\n", i,
                    b.name.c_str(), b.parent, b.mirror, double(b.bind_rotation.x), double(b.bind_rotation.y),
                    double(b.bind_rotation.z), double(b.bind_rotation.w), double(b.bind_translation[0]),
                    double(b.bind_translation[1]), double(b.bind_translation[2]), double(b.scale[0]), double(b.scale[1]),
                    double(b.scale[2]));
    }
    return 0;
}

int cmd_check(BigArchive& archive) {
    const std::vector<EaglSkeleton> skeletons = load_skeletons(archive);
    float worst_bind = 0;
    for (const EaglSkeleton& s : skeletons) worst_bind = std::max(worst_bind, bind_error(s));

    std::vector<std::string> banks;
    for (const BigEntry& e : archive.entries()) {
        std::string p = e.path;
        std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return char(c == '/' ? '\\' : std::tolower(c)); });
        const std::string prefix = "data\\actors\\anims\\";
        if (p.starts_with(prefix) && p.ends_with(".dat")) banks.push_back(p.substr(prefix.size(), p.size() - prefix.size() - 4));
    }
    std::sort(banks.begin(), banks.end());

    std::size_t clips = 0, keys = 0, samples = 0, events = 0, no_skeleton = 0, skipped = 0, player_failures = 0;
    float worst_key = 0, worst_sample = 0;
    std::string worst_key_clip, worst_sample_clip;
    for (const std::string& name : banks) {
        const EaglBank bank = load_bank(archive, name);
        float bank_worst = 0;
        for (const EaglClip& clip : bank.clips) {
            ++clips;
            events += clip.events.size();
            skipped += clip.skipped_dofs;
            for (const auto& ch : clip.quat_channels)
                for (const Quat& q : ch.values) {
                    ++keys;
                    const float e = unit_error(q);
                    bank_worst = std::max(bank_worst, e);
                    if (e > worst_key) worst_key = e, worst_key_clip = clip.name;
                }
            bool found = false;
            const EaglSkeleton skeleton = skeleton_for(skeletons, clip, &found);
            if (!found) ++no_skeleton;
            EaglPose pose(skeleton);
            // Every quarter frame, so both keys and interpolated poses are covered.
            for (int step = 0; step <= (clip.frames - 1) * 4; ++step) {
                sample(clip, float(step) * 0.25f, pose);
                for (const Quat& q : pose.rotation) {
                    ++samples;
                    const float e = unit_error(q);
                    if (!(e <= worst_sample)) worst_sample = e, worst_sample_clip = clip.name;
                }
                for (const Vec3& t : pose.translation)
                    if (!std::isfinite(t[0] + t[1] + t[2])) worst_sample = INFINITY, worst_sample_clip = clip.name;
            }
            // Player: 60 Hz ticks to the end; it must stop on the last frame having reported every event once.
            EaglPlayer player(skeleton);
            std::size_t fired = 0;
            player.play(clip);
            for (int tick = 0; tick < clip.frames * 3 + 8 && !player.finished(); ++tick)
                player.advance(1.0f / 60.0f, [&](const EaglEvent&) { ++fired; });
            player.advance(1.0f / 60.0f, [&](const EaglEvent&) { ++fired; });
            if (!player.finished() || player.frame() != float(clip.frames - 1) || fired != clip.events.size()) ++player_failures;
            // Cross-fade back into the same clip from its held last pose: half way through the 0.25 s the pose is
            // the half blend of that pose and frame 2.5, afterwards the plain sample. Then two loops fire every
            // event twice.
            if (clip.frames > 12) {
                EaglPose held(skeleton), target(skeleton), expect(skeleton);
                sample(clip, float(clip.frames - 1), held);
                sample(clip, 2.5f, target);
                eagl_blend(held, target, 0.5f, expect);
                player.cross_fade(clip);
                player.advance(0.125f);
                float diff = 0;
                for (std::size_t i = 0; i < expect.rotation.size(); ++i) {
                    const Quat &g = player.pose().rotation[i], &e = expect.rotation[i];
                    diff = std::max({diff, std::fabs(g.x - e.x), std::fabs(g.y - e.y), std::fabs(g.z - e.z), std::fabs(g.w - e.w),
                                     length(player.pose().translation[i] - expect.translation[i])});
                }
                player.advance(0.25f);
                sample(clip, 7.5f, target);
                for (std::size_t i = 0; i < target.rotation.size(); ++i)
                    diff = std::max({diff, std::fabs(player.pose().rotation[i].w - target.rotation[i].w),
                                     length(player.pose().translation[i] - target.translation[i])});
                fired = 0;
                player.play(clip, true);
                const int ticks = (clip.frames - 1) * 6 - 1;  // just short of two periods of frames - 1 at 1/3 frame a tick
                for (int tick = 0; tick < ticks; ++tick) player.advance(1.0f / 60.0f, [&](const EaglEvent&) { ++fired; });
                if (diff > 1e-4f || player.fading() || player.finished() || fired != clip.events.size() * 2) ++player_failures;
            }
        }
        std::printf("%-8s %3zu clips, worst key |len-1| %.5f\n", name.c_str(), bank.clips.size(), double(bank_worst));
    }
    std::printf("skeletons: %zu, worst |bind model x inverse bind - I| %.2g\n", skeletons.size(), double(worst_bind));
    std::printf("banks: %zu, clips: %zu, events: %zu, clips without a MIS3 skeleton: %zu, skipped dofs: %zu\n", banks.size(),
                clips, events, no_skeleton, skipped);
    std::printf("stored quaternion keys: %zu, worst |len-1| %.5f (%s)\n", keys, double(worst_key), worst_key_clip.c_str());
    std::printf("sampled quaternions (every 1/4 frame): %zu, worst |len-1| %.5f (%s)\n", samples, double(worst_sample),
                worst_sample_clip.c_str());
    std::printf("player run-throughs that failed: %zu\n", player_failures);
    return worst_key < 0.01f && worst_sample < 0.01f && player_failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string cmd = argc > 2 ? argv[2] : "";
    try {
        if (argc > 2) {
            BigArchive archive(std::string(argv[1]) + "/DRIVING/MIS3.VIV");
            if (cmd == "list" && argc == 4) return cmd_list(archive, argv[3]);
            if (cmd == "dump" && argc == 6) return cmd_dump(archive, argv[3], argv[4], std::strtof(argv[5], nullptr));
            if (cmd == "skel" && argc == 4) return cmd_skel(archive, argv[3]);
            if (cmd == "check" && argc == 3) return cmd_check(archive);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "nfeagl: %s\n", e.what());
        return 1;
    }
    std::fprintf(stderr, "usage: nfeagl <gamedir> list <bank> | dump <bank> <clip> <frame> | skel <n> | check\n");
    return 2;
}
