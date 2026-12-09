#include "driving/special_vehicles.hpp"

#include <algorithm>
#include <cmath>

namespace nf::driving {
namespace {

constexpr float kDt = 1.0f / 60.0f;
constexpr float kFullTurn = 6.2831853f;
// The stock Vanquish approaches 28 m/s under thrust and coasts with a
// roughly two-second time constant. The land-based gear limit is higher.
constexpr float kSubTopSpeed = 28.0f;
constexpr float kSubDrag = 0.5f;

Mat4 mat_from_axes(const Vec3& x, const Vec3& y, const Vec3& z, const Vec3& t) {
    return {x[0], x[1], x[2], 0, y[0], y[1], y[2], 0, z[0], z[1], z[2], 0, t[0], t[1], t[2], 1};
}

float floor_at(const TrackCollision& c, const Vec3& p, float fallback) {
    GroundHit g;
    if (c.ground_below({p[0], p[1] + 50.0f, p[2]}, g)) return g.point[1];
    return fallback;
}

}  // namespace

Submarine::Submarine(const VehicleParams& params, float top_speed)
    : top_speed_(std::min(top_speed, kSubTopSpeed)),
      thrust_response_(params.max_acc > 0 ? kSubDrag * params.max_acc / 2.75f : kSubDrag),
      brake_accel_(params.max_brake > 0 ? params.max_brake * 6.0f : 18.0f) {}

void Submarine::reset(const Vec3& pos, float yaw) {
    pos_ = pos;
    yaw_ = yaw;
    pitch_ = roll_ = speed_ = throttle_ = 0;
    yaw_rate_ = pitch_rate_ = 0;
}

Vec3 Submarine::forward() const {
    const float cp = std::cos(pitch_);
    return {std::sin(yaw_) * cp, std::sin(pitch_), std::cos(yaw_) * cp};
}

void Submarine::step(const FlightInput& in, const TrackCollision& collision, bool trim_pitch) {
    boost_ = std::max(boost_ - kDt, 0.0f);
    const float thrust = std::clamp(in.gas - in.brake, -1.0f, 1.0f);
    throttle_ += std::clamp(thrust - throttle_, -2.0f * kDt, 2.0f * kDt);
    if (thrust * speed_ < 0) {
        // Braking against motion sheds speed before engaging reverse thrust.
        speed_ -= std::copysign(std::min(std::abs(speed_), std::abs(thrust) * brake_accel_ * kDt), speed_);
    } else {
        const float target = thrust * top_speed_ * (boost_ > 0 ? 1.5f : 1.0f);
        const float response = thrust == 0 ? kSubDrag : thrust_response_;
        speed_ += (target - speed_) * std::min(1.0f, response * kDt);
    }

    // The rudder and dive planes gain authority as the sub moves through water.
    const float rudder = std::min(std::abs(speed_) / 8.0f, 1.0f);
    const float want_yaw_rate = in.steer * rudder;
    yaw_rate_ += (want_yaw_rate - yaw_rate_) * (6.5f * kDt);
    yaw_ = std::remainder(yaw_ + yaw_rate_ * kDt, kFullTurn);
    const float want_roll = -0.40f * yaw_rate_;
    roll_ += (want_roll - roll_) * (3.0f * kDt);

    float want_pitch_rate = -in.pitch * std::min(std::abs(speed_) / 5.0f, 1.0f) * 1.55f;
    if (trim_pitch) {
        const float want_pitch = -in.pitch * 0.5f;
        want_pitch_rate = (want_pitch - pitch_) * 3.0f;
    }
    const float pitch_response = in.pitch == 0 ? 10.0f : 2.85f;
    pitch_rate_ += (want_pitch_rate - pitch_rate_) * (pitch_response * kDt);
    pitch_ = std::remainder(pitch_ + pitch_rate_ * kDt, kFullTurn);
    // Check the hull's movement against walls, floors and overhangs.
    const Vec3 swim = forward() * (speed_ * kDt);
    SegmentHit obstacle;
    if (std::abs(speed_) > 0.5f && collision.segment_hit(pos_, pos_ + swim, obstacle)) {
        speed_ *= 0.2f;
    } else {
        pos_ += swim;
    }
    // Neutral buoyancy holds depth with level planes. Probe for the seabed
    // from the hull so an overhang cannot be mistaken for the floor.
    const float keel = 2.0f;
    GroundHit floor;
    if (collision.ground_below(pos_, floor) && pos_[1] < floor.point[1] + keel) {
        const Vec3 clear{pos_[0], floor.point[1] + keel, pos_[2]};
        if (!collision.segment_hit(pos_, clear, obstacle)) pos_ = clear;
    }
}

float Submarine::rpm() const { return 800.0f + std::abs(throttle_) * 5000.0f; }

CameraTarget Submarine::camera_target() const {
    CameraTarget t;
    t.position = pos_;
    t.forward = forward();
    const Vec3 level_right{std::cos(yaw_), 0, -std::sin(yaw_)};
    const Vec3 pitched_up = cross(t.forward, level_right);
    t.right = level_right * std::cos(roll_) + pitched_up * std::sin(roll_);
    t.up = cross(t.forward, t.right);
    t.velocity = t.forward * speed_;
    t.speed = std::abs(speed_);
    return t;
}

Mat4 Submarine::model_matrix() const {
    const auto target = camera_target();
    return mat_from_axes(target.right, target.up, target.forward, pos_);
}

Ultralight::Ultralight(const VehicleParams& params, float top_speed)
    : top_speed_(top_speed), accel_(params.max_acc > 0 ? params.max_acc : 3.0f) {}

void Ultralight::reset(const Vec3& pos, float yaw) {
    pos_ = pos;
    yaw_ = yaw;
    pitch_ = roll_ = throttle_ = 0;
    speed_ = top_speed_ * 0.5f;
}

Vec3 Ultralight::forward() const {
    const float cp = std::cos(pitch_);
    return {std::sin(yaw_) * cp, std::sin(pitch_), std::cos(yaw_) * cp};
}

void Ultralight::step(const FlightInput& in, const TrackCollision& collision) {
    boost_ = std::max(boost_ - kDt, 0.0f);
    throttle_ += std::clamp(in.gas - in.brake - throttle_, -1.5f * kDt, 1.5f * kDt);
    const float target = (0.25f + 0.75f * throttle_) * top_speed_ * (boost_ > 0 ? 1.4f : 1.0f);
    const float rate = accel_ * kDt;
    speed_ += std::clamp(target - speed_, -rate * 0.5f, rate);
    // Banking turn: roll follows stick, yaw follows roll.
    roll_ += std::clamp(-in.steer * 0.7f - roll_, -2.0f * kDt, 2.0f * kDt);
    yaw_ += -roll_ * (0.4f + 0.6f * std::min(1.0f, speed_ / top_speed_)) * 1.2f * kDt;
    const float want_pitch = std::clamp(-in.pitch * 0.45f, -0.45f, 0.45f);
    pitch_ += std::clamp(want_pitch - pitch_, -1.0f * kDt, 1.0f * kDt);
    // Stall: below fly speed the nose drops and she sinks [INFERENCE].
    const float fly = top_speed_ * 0.45f;
    float sink = 0;
    if (speed_ < fly) sink = (fly - speed_) * 0.6f;
    pos_ += forward() * (speed_ * kDt);
    pos_[1] -= sink * kDt;
    // NO_WORLD_COLLISIONS: only the terrain clamp (never through the ground) + soft ceiling.
    const float floor = floor_at(collision, pos_, pos_[1] - 100.0f);
    pos_[1] = std::clamp(pos_[1], floor + 2.5f, floor + 220.0f);
}

float Ultralight::rpm() const { return 1200.0f + std::abs(throttle_) * 4800.0f; }

CameraTarget Ultralight::camera_target() const {
    CameraTarget t;
    t.position = pos_;
    t.forward = forward();
    t.right = {std::cos(yaw_), 0, -std::sin(yaw_)};
    t.up = {0, 1, 0};
    t.velocity = forward() * speed_;
    t.speed = std::abs(speed_);
    return t;
}

Mat4 Ultralight::model_matrix() const {
    const float cr = std::cos(roll_), sr = std::sin(roll_);
    const Vec3 f = forward();
    Vec3 r = {std::cos(yaw_), 0, -std::sin(yaw_)};
    Vec3 u = cross(f, r);
    // Apply roll about the forward axis.
    r = r * cr + u * sr;
    u = cross(f, r);
    return mat_from_axes(r, u, f, pos_);
}

Snowmobile::Snowmobile(const VehicleParams& params, float top_speed)
    : top_speed_(top_speed), accel_(params.max_acc > 0 ? params.max_acc : 2.5f) {}

void Snowmobile::reset(const Vec3& pos, float yaw) {
    pos_ = pos;
    up_ = {0, 1, 0};
    yaw_ = yaw;
    yaw_rate_ = 0;
    speed_ = throttle_ = 0;
}

Vec3 Snowmobile::forward() const { return {std::sin(yaw_), 0, std::cos(yaw_)}; }

void Snowmobile::set_scripted_pose(const Vec3& pos, float yaw, float speed, const Vec3& up) {
    pos_ = pos;
    up_ = up;
    yaw_ = yaw;
    yaw_rate_ = 0;
    speed_ = speed;
    throttle_ = std::min(speed / top_speed_, 1.0f);
}

void Snowmobile::step(const DriveInput& in, const TrackCollision& collision) {
    boost_ = std::max(boost_ - kDt, 0.0f);
    if (in.handbrake) {
        speed_ = std::max(0.0f, speed_ - 25.0f * kDt);  // track brake digs in
    } else {
        throttle_ += std::clamp(in.gas - in.brake - throttle_, -2.0f * kDt, 2.0f * kDt);
        const float target = throttle_ * top_speed_ * (boost_ > 0 ? 1.4f : 1.0f);
        const float rate = (target > speed_ ? accel_ : accel_ * 3.0f) * kDt;
        speed_ += std::clamp(target - speed_, -rate, rate);
    }
    // Ski steering: agile at crawl, lazy at speed; slides wide when steered hard and fast.
    const float grip = std::min(1.0f, 12.0f / (4.0f + speed_));
    const float target_rate = in.steer * (0.5f + 1.6f * grip);
    yaw_rate_ += (target_rate - yaw_rate_) * (kDt / 0.15f);
    yaw_ += yaw_rate_ * kDt;
    const Vec3 step = forward() * (speed_ * kDt);
    // Wall probe so the sled cannot tunnel through mountainsides.
    SegmentHit hit;
    if (speed_ > 1.0f && collision.segment_hit(pos_ + Vec3{0, 0.5f, 0}, pos_ + step + Vec3{0, 0.5f, 0}, hit) &&
        hit.normal[1] < 0.5f) {
        speed_ *= 0.2f;
    } else {
        pos_ += step;
    }
    // Ground following (0.35 m ride height); falls back to the current height over voids.
    GroundHit g;
    if (collision.ground_below({pos_[0], pos_[1] + 3.0f, pos_[2]}, g)) pos_[1] = g.point[1] + kRideHeight;
}

float Snowmobile::rpm() const { return 900.0f + std::abs(throttle_) * 4500.0f + speed_ * 20.0f; }

CameraTarget Snowmobile::camera_target() const {
    CameraTarget t;
    t.position = pos_;
    t.forward = forward();
    t.right = {std::cos(yaw_), 0, -std::sin(yaw_)};
    t.up = up_;
    t.velocity = forward() * speed_;
    t.speed = std::abs(speed_);
    return t;
}

Mat4 Snowmobile::model_matrix() const {
    const Vec3 side = cross(up_, forward());
    const Vec3 right = side * (1.0f / length(side));
    return mat_from_axes(right, up_, cross(right, up_), pos_);
}

}  // namespace nf::driving
