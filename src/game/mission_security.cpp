#include "game/mission.hpp"
#include "game/weapons.hpp"

#include <algorithm>
#include <cmath>

namespace nf {

namespace {

constexpr float kDeployStart = 120;
constexpr float kOpenPose = 150;
constexpr float kRetractedPose = 179;
constexpr float kScanFrames = 3 * FrameTiming::kReferenceHz;
constexpr float kLostSightFrames = .5f * FrameTiming::kReferenceHz;
constexpr float kShotInterval = .1f * FrameTiming::kReferenceHz;
constexpr float kSightRangeSquared = 2500.0f;
// GT_Update passes &weapon_data[96] to Bullet_init.
constexpr int kCeilingGunWeapon = 96;
constexpr int kCeilingGunShotSound = 0x4e7;

// Rotate a deployed piece around its track position. Gun meshes face local +Z.
Mat4 aim_gun_part(Mat4 pose, const Vec3& forward) {
    const Vec3 right = normalised(cross(Vec3{0, 1, 0}, forward));
    if (length(right) < .001f) return pose;
    const Vec3 up = cross(forward, right);
    for (int i = 0; i < 3; ++i) {
        pose[i] = right[i];
        pose[4 + i] = up[i];
        pose[8 + i] = forward[i];
    }
    return pose;
}

}  // namespace

void MissionSystem::update_vision(World& world, float frames) {
    if (entry_.base != 0x07000009) return;  // Nightshift carries the glasses from the garage.
    const Player* bond = world.player(0);
    if (!bond || !bond->alive() || !bond->enabled() || state_ != State::Playing ||
        script_camera() || weapons_.guided_projectile(0)) {
        vision_mode_ = VisionMode::Off;
        return;
    }
    // HUD_MonitorNightSight: normal → NightSight → X-Ray → normal. The
    // battery drains at one frame per frame and charges three times as fast.
    if (world.input(0).pressed(kActVision) && vision_charge_ > 0)
        vision_mode_ = static_cast<VisionMode>((unsigned(vision_mode_) + 1) % 3);
    if (vision_mode_ == VisionMode::Off) {
        vision_charge_ = std::min(kVisionMaxCharge, vision_charge_ + 3 * frames);
    } else {
        vision_charge_ = std::max(0.0f, vision_charge_ - frames);
        if (vision_charge_ == 0) vision_mode_ = VisionMode::Off;
    }
}

void MissionSystem::update_ceiling_guns(World& world, float frames) {
    if ((level_id_ != 0x0700000a && level_id_ != 0x0700000b) || !character_bank_) return;
    const auto& placements = level_.placements();
    const auto& chunks = level_.chunks();
    if (!ceiling_guns_loaded_) {
        ceiling_guns_loaded_ = true;
        const auto& statics = level_.map()->chunk.statics;
        for (std::size_t i = 0; i < placements.size(); ++i) {
            const auto& p = placements[i];
            if (p.instance >= statics.size()) continue;
            const auto& entry = statics[p.instance];
            if ((entry.flags & 0x8000) || entry.object_class() != 0x27 || entry.param(0) != 1) continue;
            CeilingGun gun;
            gun.placement = i;
            gun.wake_channel = std::uint16_t(entry.param(4));
            gun.stop_channel = std::uint16_t(entry.param(5));
            for (std::size_t track = 0; track < gun.tracks.size(); ++track) {
                const auto hash = entry.param(std::int32_t(track) + 2);
                const auto found = std::find_if(scripts_.begin(), scripts_.end(),
                    [hash](const auto& script) { return script.first == hash; });
                if (found == scripts_.end()) break;
                auto& player = gun.tracks[track];
                player = std::make_unique<CutscenePlayer>(&found->second, hash, this, character_bank_);
                player->set_origin(p.transform);
                player->play(false);
                player->tick(0);
            }
            if (!gun.tracks[0] || !gun.tracks[1]) continue;
            gun.aim = normalised(Vec3{p.transform[8], 0, p.transform[10]});
            ceiling_guns_.push_back(std::move(gun));
        }
    }

    Player* bond = world.player(0);
    using GunState = CeilingGun::State;
    for (CeilingGun& gun : ceiling_guns_) {
        objects_->hide_placement(gun.placement);
        const auto& origin = placements[gun.placement].transform;
        const Vec3 pivot{origin[12], origin[13], origin[14]};
        const Vec3 muzzle_base = pivot - Vec3{0, .12f, 0};
        const bool armed = state_ == State::Playing && !channels_.on(gun.stop_channel);
        const bool tripped = armed && channels_.on(gun.wake_channel);
        const Vec3 target = bond ? bond->eye() : muzzle_base;
        const Vec3 delta = target - muzzle_base;
        const bool sees_bond = gun.state == GunState::Tracking && armed &&
            bond && bond->alive() && bond->enabled() &&
            dot(delta, delta) < kSightRangeSquared && delta[1] < .25f &&
            world.collision().line_of_sight(muzzle_base, target, pick::kIgnoreGhost) &&
            (!moving_geometry_ || moving_geometry_->line_of_sight(muzzle_base, target, pick::kIgnoreGhost)) &&
            (!world.objects().scenery() ||
             world.objects().scenery()->line_of_sight(muzzle_base, target, pick::kIgnoreGhost));

        float pose = gun.pose_frame;
        if (gun.state == GunState::Hidden && tripped) {
            gun.state = GunState::Deploying;
            gun.scan_frames = gun.lost_frames = gun.shot_cooldown = 0;
            pose = kDeployStart;
        }
        gun.muzzle_flash = std::max(0.0f, gun.muzzle_flash - frames);
        switch (gun.state) {
        case GunState::Hidden:
            break;
        case GunState::Deploying:
            pose = std::min(kOpenPose, pose + frames);
            if (pose >= kOpenPose) gun.state = GunState::Scanning;
            break;
        case GunState::Scanning: {
            gun.scan_frames += frames;
            const float yaw = .85f * std::sin(gun.scan_frames * .05f);
            gun.aim = normalised(Vec3{origin[8] * std::cos(yaw) + origin[0] * std::sin(yaw),
                                     -.22f, origin[10] * std::cos(yaw) + origin[2] * std::sin(yaw)});
            if (!armed) gun.state = GunState::Retracting;
            else if (gun.scan_frames >= kScanFrames) gun.state = GunState::Tracking;
            break;
        }
        case GunState::Tracking:
            if (sees_bond) {
                gun.lost_frames = 0;
                const Vec3 direction = normalised(delta);
                const float turn = std::min(1.0f, frames * .065f);
                gun.aim = normalised(gun.aim * (1 - turn) + direction * turn);
                gun.shot_cooldown -= frames;
                if (gun.shot_cooldown <= 0 && dot(gun.aim, direction) > .99f) {
                    WeaponSystem::Shooter shot;
                    shot.origin = muzzle_base;
                    shot.direction = gun.aim;
                    shot.owner_aiming = true;
                    weapons_.fire(shot, kCeilingGunWeapon, kCeilingGunShotSound);
                    gun.shot_cooldown = kShotInterval;
                    gun.muzzle_flash = 2;
                }
                music(2, 1);  // GT_Update: combat cue while it has a target
            } else {
                gun.lost_frames += frames;
                if (!armed || (!tripped && gun.lost_frames >= kLostSightFrames))
                    gun.state = GunState::Retracting;
            }
            break;
        case GunState::Retracting:
            pose = std::min(kRetractedPose, pose + frames);
            if (pose >= kRetractedPose) {
                gun.state = GunState::Hidden;
                pose = 0;
                for (auto& track : gun.tracks) track->play(false);
            }
            break;
        }

        for (auto& track : gun.tracks) {
            if (pose != gun.pose_frame) track->tick(pose == 0 ? 0 : pose - gun.pose_frame);
            for (auto sound : track->take_sounds()) {
                if (sound.action != CutscenePlayer::SoundAction::Start) continue;
                sound.pos = pivot;
                sound.positional = true;
                sounds_.push_back({sound});
                if (hooks_.sound) hooks_.sound(sound.id, pivot, true);
            }
            for (const auto& part : track->entities()) {
                const auto ref = character_bank_->find_model(part.hash);
                if (!ref || ref->chunk >= chunks.size() ||
                    chunks[ref->chunk].entry.hash != character_bank_->chunks()[ref->chunk].entry.hash ||
                    ref->model >= chunks[ref->chunk].chunk.models.size()) continue;
                Mat4 matrix = part.transform;
                if (part.hash == 0x020005ab) {  // muzzle flash
                    if (gun.muzzle_flash <= 0) continue;
                    matrix = aim_gun_part(origin, gun.aim);
                    const Vec3 muzzle = muzzle_base + gun.aim * .45f;
                    matrix[12] = muzzle[0];
                    matrix[13] = muzzle[1];
                    matrix[14] = muzzle[2];
                } else if (gun.state == GunState::Scanning || gun.state == GunState::Tracking) {
                    if (part.hash == 0x020005a6)  // gun pivot
                        matrix = aim_gun_part(matrix, normalised(Vec3{gun.aim[0], 0, gun.aim[2]}));
                    if (part.hash == 0x020005a8 || part.hash == 0x020005a9)
                        matrix = aim_gun_part(matrix, gun.aim);
                }
                script_models_.push_back({ref->chunk, ref->model, gun.placement, matrix});
            }
        }
        gun.pose_frame = pose;
    }
}

}  // namespace nf
