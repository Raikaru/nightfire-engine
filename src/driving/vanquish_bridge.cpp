#include "driving/mission.hpp"

#include <algorithm>
#include <cmath>

namespace nf::driving {
namespace {

constexpr int kBridgeElement = 320;
constexpr float kBridgeTick = 1.0f / 60.0f;
// The 75-key-frame jump is timed to its just-under-five-second NIS mix.
constexpr float kSceneFramesPerTick = 15.0f * kBridgeTick;

Vec3 position_of(const Mat4& pose) { return {pose[12], pose[13], pose[14]}; }

}  // namespace

void Mission::load_vanquish_bridge() {
    const auto trigger = std::ranges::find(data_.triggers, kBridgeElement, &Trigger::element);
    if (trigger == data_.triggers.end() || trigger->radius <= 0) return;
    vanquish_bridge_trigger_ = *trigger;
    vanquish_bridge_camera_ = ScenePath::load(level_.carp(), "path_CameraBridgeJump");
    vanquish_bridge_car_ = ScenePath::load(level_.carp(), "path_STDVanquishBridgeJump");
}

bool Mission::begin_vanquish_bridge(const Vec3& previous) {
    // With the script running, its own EControlToSpline starts the jump (see tick_script_ride).
    if (script_ || !vanquish_bridge_trigger_) return false;
    const Trigger& trigger = *vanquish_bridge_trigger_;
    const Vec3 pos = session_.player_position();
    const Vec3 step = pos - previous;
    const float step2 = dot(step, step);
    Vec3 nearest = pos;
    if (step2 > 1e-6f && step2 < 25.0f)
        nearest = previous + step * std::clamp(dot(trigger.pos - previous, step) / step2, 0.0f, 1.0f);

    // el320 arms the sequence on the approach. Keep live control on the ramp
    // until the car is alongside the first authored position key.
    if (length(nearest - trigger.pos) <= trigger.radius) vanquish_bridge_armed_ = true;
    if (!vanquish_bridge_armed_) return false;
    const Mat4 takeoff = vanquish_bridge_car_.pose(0);
    const Vec3 forward{takeoff[0], 0, takeoff[2]};
    const Vec3 delta = position_of(takeoff) - pos;
    if (length(delta) > 8.0f || dot(delta, forward) > 2.0f || dot(session_.player_forward(), forward) < 0.35f)
        return false;

    vanquish_bridge_entry_offset_ = pos - position_of(takeoff);
    vanquish_bridge_ticks_ = 0;
    vanquish_bridge_trigger_.reset();
    sfx_.push_back({std::string(kVanquishBridgeMix), pos, 1.0f, true});
    sample_vanquish_bridge(0);
    return true;
}

bool Mission::tick_vanquish_bridge() {
    if (vanquish_bridge_ticks_ < 0) return false;
    const float end = vanquish_bridge_car_.end_frame();
    const float frame = std::min(end, float(++vanquish_bridge_ticks_) * kSceneFramesPerTick);
    const bool landed = frame >= end;
    sample_vanquish_bridge(frame, landed);
    if (landed) {
        vanquish_bridge_ticks_ = -1;
        vanquish_scene_camera_.reset();
        vanquish_last_ground_ = session_.player_position();
        vanquish_last_yaw_ = std::atan2(session_.player_forward()[0], session_.player_forward()[2]);
        vanquish_fall_time_ = 0.0f;
        finish_vanquish_bridge_encounter();
    }
    return true;
}

void Mission::sample_vanquish_bridge(float frame, bool rejoin) {
    Mat4 pose = vanquish_bridge_car_.pose(frame);
    // Ease the live car's small remaining offset into the authored track.
    const float t = std::min(frame / 10.0f, 1.0f);
    const float weight = 1.0f - t * t * (3.0f - 2.0f * t);
    const Vec3 pos = position_of(pose) + vanquish_bridge_entry_offset_ * weight;
    std::copy(pos.begin(), pos.end(), pose.begin() + 12);
    Vec3 velocity = frame == 0 ? session_.vehicle().body().velocity()
                               : (pos - session_.player_position()) * (1.0f / kBridgeTick);
    if (rejoin) velocity[1] = 0;  // hand off at the authored landing height on the solid road
    session_.set_scene_car_pose(pose, velocity, rejoin);

    const Mat4 camera = vanquish_bridge_camera_.pose(frame);
    const Vec3 eye = position_of(camera);
    vanquish_scene_camera_ = CameraPose{.eye = eye, .target = eye + Vec3{camera[0], camera[1], camera[2]},
                                       .up = {camera[4], camera[5], camera[6]}, .fovy = 0.88f};
}

}  // namespace nf::driving
