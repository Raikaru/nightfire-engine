#include "game/ronin_visuals.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "assets/anim.hpp"
#include "assets/character.hpp"
#include "assets/cutscene.hpp"

namespace nf {
namespace {

constexpr std::uint32_t kCaseScript = 0x06000044;
constexpr std::uint32_t kGunScript = 0x06000045;
constexpr std::uint32_t kGunReceiver = 0x0200035a;
constexpr std::uint32_t kMuzzleFlash = 0x02000361;
constexpr std::uint32_t kPickupCase = 0x02000366;
constexpr float kDeployedFrame = 100.0f;
constexpr std::size_t kKeyBytes = 48;

std::optional<Placement> model(const Level& level, const CharacterBank& bank, std::uint32_t hash) {
    const auto ref = bank.find_model(hash);
    if (!ref || ref->chunk >= level.chunks().size() ||
        level.chunks()[ref->chunk].entry.hash != bank.chunks()[ref->chunk].entry.hash ||
        ref->model >= level.chunks()[ref->chunk].chunk.models.size()) return std::nullopt;
    return Placement{ref->chunk, ref->model, 0, identity()};
}

Mat4 aim_rotation(float yaw, float pitch) {
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    return {cy, 0, -sy, 0, -sy * sp, cp, -cy * sp, 0, sy * cp, sp, cy * cp, 0, 0, 0, 0, 1};
}

}  // namespace

RoninVisuals::RoninVisuals(const Level& level, const CharacterBank& bank) {
    const auto case_script = bank.cutscenes().find(kCaseScript);
    const auto gun_script = bank.cutscenes().find(kGunScript);
    if (case_script == bank.cutscenes().end() || gun_script == bank.cutscenes().end()) return;
    try {
        if (add_tracks(level, bank, parse_cutscene_bin(case_script->second)) &&
            add_tracks(level, bank, parse_cutscene_bin(gun_script->second))) {
            pickup_ = model(level, bank, kPickupCase);
        }
    } catch (const FormatError&) {
        tracks_.clear();
        muzzle_track_.reset();
    }
}

bool RoninVisuals::add_tracks(const Level& level, const CharacterBank& bank, const CutsceneBin& bin) {
    std::vector<int> track_for_stream(bin.scripts.size(), -1);
    for (std::size_t i = 0; i < bin.scripts.size(); ++i) {
        const auto& stream = bin.scripts[i];
        const auto commands = decode_stream(stream);
        const auto start = std::find_if(commands.begin(), commands.end(), [](const ScriptCommand& command) {
            return command.op == std::uint8_t(CutsceneOp::EntityStart);
        });
        if (start == commands.end()) continue;
        ScriptCursor args(start->payload);
        const auto hash = args.u32();
        const bool linked = args.u8() != 0;
        const auto link = args.u8();
        const auto placement = model(level, bank, hash);
        if (!placement || stream.id > stream.flags || stream.flags >= bin.keys.size() / kKeyBytes) return false;
        if (linked && (link >= i || track_for_stream[link] < 0)) return false;

        Track track{*placement, {}, linked ? track_for_stream[link] : -1, hash};
        for (std::size_t key = stream.id; key <= stream.flags; ++key) {
            const auto bytes = slice(bin.keys, key * kKeyBytes, kKeyBytes);
            track.keys.push_back({
                {load<float>(bytes, 0), load<float>(bytes, 4), load<float>(bytes, 8)},
                {load<float>(bytes, 16), load<float>(bytes, 20), load<float>(bytes, 24), load<float>(bytes, 28)},
                load<float>(bytes, 44),
            });
        }
        track_for_stream[i] = int(tracks_.size());
        if (hash == kMuzzleFlash && track.parent >= 0) muzzle_track_ = tracks_.size();
        tracks_.push_back(std::move(track));
    }
    return true;
}

Mat4 RoninVisuals::Track::sample(float time) const {
    const auto upper = std::upper_bound(keys.begin(), keys.end(), time, [](float frame, const Key& key) {
        return frame < key.time;
    });
    const auto& a = upper == keys.begin() ? keys.front() : *(upper - 1);
    const auto& b = upper == keys.end() || upper == keys.begin() ? a : *upper;
    const float weight = b.time > a.time ? (time - a.time) / (b.time - a.time) : 0.0f;
    const auto q = slerp_acc(a.rotation, b.rotation, weight);
    return quat_trans_to_mat({q[0], q[1], q[2], q[3]}, a.position * (1 - weight) + b.position * weight);
}

void RoninVisuals::append(std::vector<Placement>& out, const Mat4& base, float openness, float yaw, float pitch,
                          bool muzzle_flash, bool closing) const {
    if (!ready()) return;
    const float open = std::clamp(openness, 0.0f, 1.0f);
    if (open == 0.0f) {
        Placement pickup = *pickup_;
        pickup.transform = base;
        out.push_back(pickup);
        return;
    }

    const float frame = kDeployedFrame * (closing ? 2.0f - open : open);
    const auto aim = aim_rotation(yaw * open, pitch * open);
    std::array<Mat4, kTrackCount> poses;
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        const auto& track = tracks_[i];
        auto local = track.sample(frame);
        if (track.model_hash == kGunReceiver) local = mul(local, aim);
        const auto& parent = track.parent < 0 ? base : poses[std::size_t(track.parent)];
        poses[i] = mul(parent, local);
        if (track.model_hash == kMuzzleFlash && !muzzle_flash) continue;
        Placement placement = track.placement;
        placement.transform = poses[i];
        out.push_back(placement);
    }
}

Vec3 RoninVisuals::muzzle(const Mat4& base, float yaw, float pitch) const {
    if (!ready()) return transform_point(base, {});
    const auto& flash = tracks_[*muzzle_track_];
    const auto receiver = tracks_[std::size_t(flash.parent)].sample(kDeployedFrame);
    const Mat4 gun = mul(base, mul(receiver, aim_rotation(yaw, pitch)));
    return transform_point(gun, transform_point(flash.sample(kDeployedFrame), {}));
}

}  // namespace nf
