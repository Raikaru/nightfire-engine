#include "driving/mission.hpp"

#include <algorithm>
#include <cmath>

namespace nf::driving {
namespace {

constexpr int kTicksPerSecond = 60;
// AIEl slots counted by the six death rules which release the cargo plane.
constexpr int kFinaleSleds[] = {13, 14, 19};
constexpr int kFinaleHelicopters[] = {9, 11, 20};

CameraPose scene_camera(const Mat4& pose) {
    const Vec3 eye{pose[12], pose[13], pose[14]};
    return {eye, eye + Vec3{pose[0], pose[1], pose[2]}, {pose[4], pose[5], pose[6]}};
}

}  // namespace

void Mission::load_vanquish_finale() {
    const auto& carp = level_.carp();
    vanquish_plane_ = ScenePath::load(carp, "path_STDPlane");
    vanquish_plane_camera_ = ScenePath::load(carp, "path_CameraPlane");
    // el352 cuts to Cams slot 0 when Drake's airstrip wave spawns.
    for (const auto* entry : carp.find("Cams")) {
        const Bytes camera = carp.payload(*entry, entry->size);
        if (camera.size() < 64) continue;
        Mat4 pose;
        for (std::size_t i = 0; i < pose.size(); ++i) pose[i] = load<float>(camera, i * 4);
        const Vec3 eye{pose[12], pose[13], pose[14]};
        vanquish_airstrip_camera_ = CameraPose{eye, eye + Vec3{pose[8], pose[9], pose[10]},
                                               {pose[4], pose[5], pose[6]}};
        break;
    }
}

void Mission::start_vanquish_checkpoint(DrivingCheckpoint checkpoint) {
    std::size_t from, to;
    switch (checkpoint) {
        case DrivingCheckpoint::Village: from = 68; to = 99; break;
        case DrivingCheckpoint::Market: from = 130; to = 132; break;
        case DrivingCheckpoint::BridgeJump: from = 431; to = 432; break;
        case DrivingCheckpoint::IceLake: from = 419; to = 422; break;
        case DrivingCheckpoint::Airstrip: from = 411; to = 413; break;
        default: return;
    }
    if (to >= data_.route.size() || from >= data_.route.size()) return;
    const Vec3 direction = data_.route[to] - data_.route[from];
    const float yaw = std::atan2(direction[0], direction[2]);
    session_.place_at_start(data_.route[from], yaw);
    vanquish_last_ground_ = session_.player_position();
    vanquish_last_yaw_ = yaw;
    player_weapons_.add_gadget(GadgetKind::Smoke);
    if (checkpoint == DrivingCheckpoint::IceLake || checkpoint == DrivingCheckpoint::Airstrip)
        objective_ = "Rendezvous with Q at the extraction point";
    if (checkpoint == DrivingCheckpoint::IceLake) set_vanquish_actor(8, AiRole::Parked);
}

void Mission::begin_vanquish_extraction() {
    if (vanquish_stage_ != VanquishStage::Chase) return;
    vanquish_stage_ = VanquishStage::Approach;
    vanquish_stage_tick_ = ticks_;
    objective_ = "Rendezvous with Q at the extraction point";
    for (const int slot : {7, 8, 22, 24}) set_vanquish_actor(slot, AiRole::Pursuer, false);
}

bool Mission::vanquish_finale_target(const AiCar& actor) const {
    return (script_ ? script_->stage() == 11 : vanquish_stage_ == VanquishStage::Airstrip) &&
        (std::ranges::find(kFinaleHelicopters, actor.roster_slot) != std::end(kFinaleHelicopters) ||
         std::ranges::find(kFinaleSleds, actor.roster_slot) != std::end(kFinaleSleds));
}

std::optional<Mat4> Mission::vanquish_plane_pose() const {
    if (script_scene_) {
        // With the script, the cargo plane is element 17 on path_STDPlane, moved by the scene.
        for (const auto& actor : script_scene_->actors()) {
            if (actor.element != 17 || !actor.active) continue;
            Mat4 pose = actor.pose;
            for (int i = 0; i < 3; ++i) {
                const float forward = pose[i];
                pose[i] = -pose[8 + i];
                pose[8 + i] = forward;
            }
            return pose;
        }
        return std::nullopt;
    }
    if (vanquish_stage_ != VanquishStage::Extraction || vanquish_plane_.positions.empty()) return std::nullopt;
    const int elapsed = ticks_ - vanquish_stage_tick_;
    if (elapsed < 3 * kTicksPerSecond) return std::nullopt;
    const float frame = float(elapsed - 3 * kTicksPerSecond) * vanquish_plane_.end_frame() /
                        (14.0f * kTicksPerSecond);
    Mat4 pose = vanquish_plane_.pose(frame);
    // Scene tracks point their X axis forward. Vehicle meshes point along Z.
    for (int i = 0; i < 3; ++i) {
        const float forward = pose[i];
        pose[i] = -pose[8 + i];
        pose[8 + i] = forward;
    }
    return pose;
}

bool Mission::tick_vanquish_finale() {
    // With the script running, its own events stage the extraction (see mission_script.cpp).
    if (script_ || vanquish_stage_ == VanquishStage::Chase) return false;
    const int elapsed = ticks_ - vanquish_stage_tick_;
    const auto mix = [&](std::string_view name, bool speech = true) {
        sfx_.push_back({std::string(name), session_.player_position(), 1.0f, speech});
    };
    const auto advance_scene = [&] {
        if (hud_.message_timer > 0.0f) hud_.message_timer -= 1.0f / kTicksPerSecond;
        hud_.speed_ms = 0.0f;
        hud_.time_s = float(++ticks_) / kTicksPerSecond;
        return true;
    };
    if (vanquish_stage_ == VanquishStage::Approach) {
        if (elapsed == 6) mix(kVanquishApproachRadio);
        if (elapsed < 4 * kTicksPerSecond) return false;
        for (const int slot : kFinaleSleds) set_vanquish_actor(slot, AiRole::Pursuer);
        for (const int slot : kFinaleHelicopters) set_vanquish_actor(slot, AiRole::Heli);
        if (data_.spawns.size() > 3) {
            const Vec3 start = data_.spawns[3].pos;
            constexpr Vec3 incoming{649.0f, -288.0f, 1690.0f};
            const Vec3 facing = incoming - start;
            vanquish_last_yaw_ = std::atan2(facing[0], facing[2]);
            session_.place_at_start(start, vanquish_last_yaw_);
            vanquish_last_ground_ = session_.player_position();
            vanquish_fall_time_ = 0.0f;
            vanquish_scene_camera_ = vanquish_airstrip_camera_;
        }
        vanquish_stage_ = VanquishStage::Airstrip;
        return advance_scene();
    }
    if (vanquish_stage_ == VanquishStage::Airstrip) {
        if (elapsed < 7 * kTicksPerSecond) {
            tick_ai(clock_);
            return advance_scene();
        }
        if (elapsed == 7 * kTicksPerSecond) {
            vanquish_scene_camera_.reset();
            fire_pad_ = {};
        }
        if (elapsed == 11 * kTicksPerSecond) {
            objective_ = "Dispatch all enemies";
            message(objective_, 5.0f);
            mix(kVanquishDispatchRadio);
        }
        const int remaining = int(std::ranges::count_if(ai_, [&](const AiCar& actor) {
            return vanquish_finale_target(actor) && actor.live();
        }));
        if (elapsed >= 11 * kTicksPerSecond) hud_.enemies_remaining = remaining;
        if (remaining > 0) return false;
        hud_.enemies_remaining = -1;
        vanquish_stage_ = VanquishStage::Extraction;
        vanquish_stage_tick_ = ticks_;
        vanquish_lock_ = -1;
        projectiles_.clear();
        objective_ = "Board the cargo plane";
        hud_.objective = objective_;
        hud_.message_timer = 0;
        return advance_scene();
    }

    if (elapsed == kTicksPerSecond) mix(kVanquishCargoMix);
    if (elapsed >= 3 * kTicksPerSecond && !vanquish_plane_camera_.positions.empty()) {
        const float frame = float(elapsed - 3 * kTicksPerSecond) * vanquish_plane_camera_.end_frame() /
                            (14.0f * kTicksPerSecond);
        vanquish_scene_camera_ = scene_camera(vanquish_plane_camera_.pose(frame));
    }
    if (elapsed == 6 * kTicksPerSecond) mix(kVanquishFadeMusic, false);
    if (elapsed == 14 * kTicksPerSecond) message("Welcome aboard, 007.", 4.0f);
    if (elapsed == 17 * kTicksPerSecond) {
        state_ = MissionState::Won;
        banner_ = "MISSION COMPLETE";
        hud_.won = true;
        hud_.banner = banner_;
    }
    return advance_scene();
}

}  // namespace nf::driving
