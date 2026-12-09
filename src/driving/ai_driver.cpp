#include "driving/ai_driver.hpp"

#include <algorithm>
#include <cmath>
#include "core/rng.hpp"  // process-global game Rand stream (AI MG accuracy rolls)

namespace nf::driving {
namespace {

float yaw_of_forward(const Vec3& f) { return std::atan2(f[0], f[2]); }

// Shortest signed angle from a to b.
float angle_diff(float a, float b) {
    float d = b - a;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    return d;
}

}  // namespace

AiDriver::AiDriver(const VehicleParams& params, const PhysicsGlobals& globals, const Vec3& half_extents,
                   const WeaponSpec& weapons, AiRole role, float max_health, AiDynamics dyn, RoadHandling handling)
    : weapons_(weapons, max_health), role_(role), dyn_(dyn) {
    const float top = params.gear_limit[5] > 0 ? params.gear_limit[5] : 40.0f;
    if (dyn == AiDynamics::Car) vehicle_ = std::make_unique<Vehicle>(params, globals, half_extents, handling);
    if (dyn == AiDynamics::Sled) sled_ = std::make_unique<Snowmobile>(params, top);
    if (dyn == AiDynamics::Sub) sub_ = std::make_unique<Submarine>(params, top);
}

void AiDriver::reset(const Vec3& pos, float yaw, const TrackCollision& collision, bool body_clearance) {
    if (dyn_ == AiDynamics::Heli) {
        heli_pos_ = pos;
        heli_yaw_ = yaw;
        heli_anchor_ = pos;
        return;
    }
    if (dyn_ == AiDynamics::Sub) {
        sub_->reset(pos, yaw);
        return;
    }
    Vec3 p = pos;
    GroundHit g;
    if (collision.ground_below({p[0], p[1] + 3.0f, p[2]}, g)) p[1] = g.point[1];
    if (dyn_ == AiDynamics::Sled) {
        p[1] += 0.5f;
        sled_->reset(p, yaw);
    } else {
        p[1] += body_clearance
            ? vehicle_->body().half_extents()[1] + std::max(0.3f, vehicle_->params().spring_rest_length) + 0.2f
            : 0.6f;
        vehicle_->reset(p, yaw);
    }
    stuck_timer_ = 0;
    unstuck_phase_ = 0;
    // fire_timer_ keeps its spawn value (8 s grace: no spawn-camping).
}

Vec3 AiDriver::position() const {
    if (dyn_ == AiDynamics::Heli) return heli_pos_;
    if (dyn_ == AiDynamics::Sled) return sled_->position();
    if (dyn_ == AiDynamics::Sub) return sub_->position();
    return vehicle_->body().position();
}

Vec3 AiDriver::forward() const {
    if (dyn_ == AiDynamics::Heli) return {std::sin(heli_yaw_), 0, std::cos(heli_yaw_)};
    if (dyn_ == AiDynamics::Sled) return sled_->forward();
    if (dyn_ == AiDynamics::Sub) return sub_->forward();
    return vehicle_->body().axes().forward;
}

Mat4 AiDriver::body_matrix() const {
    if (dyn_ == AiDynamics::Sled) return sled_->model_matrix();
    if (dyn_ == AiDynamics::Sub) return sub_->model_matrix();
    if (dyn_ == AiDynamics::Heli) {
        const float c = std::cos(heli_yaw_), s = std::sin(heli_yaw_);
        return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, heli_pos_[0], heli_pos_[1], heli_pos_[2], 1};
    }
    return vehicle_->model_matrix();
}

void AiDriver::nudge(const Vec3& dp) {
    if (dyn_ == AiDynamics::Sled) sled_->nudge(dp);
    else if (dyn_ == AiDynamics::Sub) sub_->nudge(dp);
    else if (dyn_ == AiDynamics::Heli) heli_pos_ += dp;
    else vehicle_->nudge(dp);
}

float AiDriver::speed() const {
    if (dyn_ == AiDynamics::Sled) return sled_->speed();
    if (dyn_ == AiDynamics::Sub) return sub_->speed();
    if (dyn_ == AiDynamics::Heli || !vehicle_) return 0;
    return vehicle_->speed();
}

bool AiDriver::awake(const Vec3& player_pos) const { return length(position() - player_pos) < wake_range_; }

DriveInput AiDriver::lane_drive(const Vec3& from, float yaw_now, const Vec3& target, float target_speed) {
    DriveInput in;
    const float want = yaw_of_forward(target - from);
    const float d = angle_diff(yaw_now, want);
    in.steer = std::clamp(d * 2.5f, -1.0f, 1.0f);
    const float dist = length(target - from);
    const float spd = dyn_ == AiDynamics::Sled ? sled_->speed()
                                              : (vehicle_ ? vehicle_->forward_speed() : 0);
    if (std::abs(d) > 1.2f && spd > 4.0f) {
        in.brake = 0.6f;  // hairpin: slow before turning (DriveToPointTraffic)
    } else if (spd < target_speed && dist > 3.0f) {
        in.gas = 1.0f;
    } else if (spd > target_speed + 2.0f) {
        in.brake = 0.5f;
    } else if (dist > 3.0f) {
        in.gas = 0.5f;
    }
    return in;
}

DriveInput AiDriver::drive_road_target(const TrafficTarget& lane, const Vec3& pos, float yaw, float speed) {
    DriveInput control = lane_drive(pos, yaw, lane.aim, speed);
    if (!lane.grade_checked) return control;
    const float current = vehicle_->forward_speed();
    const float error = speed - current;
    if (speed < 0.45f && std::abs(current) < 1.1f)
        return {.handbrake = true};
    // Keep headroom before short street corners and elevated lane ends.
    control.gas = std::clamp(error * 0.27f, 0.0f, 1.0f);
    control.brake = std::max(control.brake, std::clamp(-error * 0.48f, 0.0f, 1.0f));
    if (control.brake > 0.0f) control.gas = 0.0f;
    return control;
}

DriveInput AiDriver::follow_traffic(const TrafficTarget& lane, const Vec3& pos, float yaw, const Vec3& player,
                                  const std::vector<Vec3>& blockers, std::vector<SoundEvent>& sfx) {
    auto following_distance = [&](const Vec3& ahead) {
        const Vec3 offset = ahead - pos;
        const float along = dot(offset, lane.heading);
        const float sideways = std::abs(offset[0] * lane.heading[2] - offset[2] * lane.heading[0]);
        return along > 0.25f && sideways < 2.25f && std::abs(offset[1]) < 2.0f ? along : 100.0f;
    };
    float gap = 100.0f;
    for (const Vec3& blocker : blockers) gap = std::min(gap, following_distance(blocker));
    const float speed = std::min(lane.speed, std::max(0.0f, (gap - 5.0f) * 0.74f));
    horn_delay_ -= kTickDt;
    if (horn_delay_ <= 0.0f && following_distance(player) < 12.0f) {
        horn_delay_ = 2.6f;
        sfx.push_back({"SFX_Horn1", pos, 0.85f});
    }
    DriveInput control = drive_road_target(lane, pos, yaw, speed);
    if (speed < 0.8f && vehicle_->speed() < 1.5f) {
        control.gas = control.brake = 0.0f;
        control.handbrake = true;
    }
    return control;
}

AiEvents AiDriver::step(const Vec3& player_pos, const Vec3& player_vel, const RoadNetwork& road, int node,
                        const TrackCollision& collision, const std::vector<Vec3>& blockers,
                        std::vector<Projectile>& projectiles, std::vector<HazardZone>& zones,
                        std::vector<SoundEvent>& sfx, float now, const TrafficTarget* traffic) {
    AiEvents ev;
    weapons_.update(kTickDt);
    if (!weapons_.alive()) return ev;  // wreck: no drive, no fire
    if (dyn_ == AiDynamics::Heli) {
        // Kinematic scripted flight (AIHelicopter_*): ease toward the mission's anchor, face the
        // player, fire rockets/bullets. Altitude comes from the anchor (rspath_* heights).
        const Vec3 to = heli_anchor_ - heli_pos_;
        const float dist = length(to);
        if (dist > 2.0f) heli_pos_ += to * (std::min(18.0f, dist * 0.8f) * kTickDt / dist);
        if (helicopter_gunner_) {
            const float turn = std::remainder(yaw_of_forward(to) - heli_yaw_, 6.2831853f);
            heli_yaw_ += std::clamp(turn, -1.2f * kTickDt, 1.2f * kTickDt);
        } else {
            heli_yaw_ = yaw_of_forward(player_pos - heli_pos_);
        }
        fire_timer_ -= kTickDt;
        if (fire_timer_ <= 0) {
            const float pd = length(player_pos - heli_pos_);
            if (pd < (strafing_pass_ ? 110.0f : 150.0f) && pd > 8.0f) {
                // Line of sight: hold fire through terrain (canopy/buildings block AI gunners).
                SegmentHit blocked;
                if (collision.segment_hit(heli_pos_, player_pos, blocked) &&
                    blocked.t * pd < pd - 4.0f) {
                    fire_timer_ = 1.0f;
                    return ev;
                }
                const Vec3 dir = (player_pos - heli_pos_) * (1.0f / pd);
                const Vec3 muzzle = heli_pos_ + dir * 4.0f;
                if (helicopter_gunner_) {
                    sfx.push_back({"SFX_HeliMachGun", muzzle, 0.68f});
                    ++ev.shots_fired;
                    if (strafing_pass_) {
                        const Vec3 lateral = player_vel - dir * dot(player_vel, dir);
                        const float chance = 0.26f * (1.0f - std::clamp(length(lateral) / 15.0f, 0.0f, 0.85f));
                        ev.mg_hit = pd < 80.0f && nf::game_rng().frand(1.0f) < chance;
                    } else {
                        ev.mg_hit = pd < 95.0f && std::fmod(now * 1.7f + heli_pos_[0] * 0.13f, 1.0f) < 0.4f;
                    }
                } else if (weapons_.spec().machine_guns) {
                    if (weapons_.fire_primary(now, muzzle, dir, 0.4f, sfx)) ++ev.shots_fired;
                }
                if (!strafing_pass_ && !weapons_.secondaries().empty())
                    if (weapons_.fire_secondary(now, muzzle, dir, false, projectiles, sfx)) ++ev.shots_fired;
                fire_timer_ = strafing_pass_ ? 5.0f : 4.0f;
            }
        }
        return ev;
    }
    const Vec3 pos = position();
    const Vec3 fwd = forward();
    const float yaw = yaw_of_forward(fwd);

    // EMP hold / smoke blindness (DisableSteering / GetBeenInSmoke equivalents).
    bool held = weapons_.emp_held();
    if (weapons_.in_smoke) smoke_blind_ = 4.0f;
    smoke_blind_ = std::max(0.0f, smoke_blind_ - kTickDt);
    weapons_.in_smoke = weapons_.in_oil = false;  // re-evaluated by the mission every tick

    // Road traffic controls and stuck-reverse recovery apply only to wheeled vehicles.
    if (dyn_ != AiDynamics::Car) traffic = nullptr;
    const bool scripted_turret = traffic && traffic->scripted_turret;
    if (dyn_ == AiDynamics::Car && role_ != AiRole::Parked && !traffic) {
        if (std::abs(vehicle_->forward_speed()) < 1.0f) stuck_timer_ += kTickDt;
        else stuck_timer_ = 0;
    }
    DriveInput in;
    Vec3 aim = pos + fwd * 10.0f;
    float fire_range = 0;
    if (held) {
        in = DriveInput{};  // DisableSteering: coast
    } else if (unstuck_phase_ > 0) {
        unstuck_phase_ -= kTickDt;
        in.brake = 1.0f;  // reverse (BRAKE at standstill selects reverse in Vehicle)
        in.steer = -1.0f;
    } else if (stuck_timer_ > 2.0f) {
        stuck_timer_ = 0;
        unstuck_phase_ = 1.5f;
    } else {
        switch (role_) {
            case AiRole::Parked: in.handbrake = true; break;
            case AiRole::Traffic: {
                if (traffic) {
                    in = follow_traffic(*traffic, pos, yaw, player_pos, blockers, sfx);
                    break;
                }
                // Cruise the lane; brake for blockers (CheckTrafficCollision). At dead ends
                // (intersection gaps) keep pushing straight onto the next span.
                Vec3 target = pos + fwd * 30.0f;
                if (node >= 0 && !road.empty()) {
                    const int nx = road.successor(node, fwd);
                    if (nx >= 0) {
                        target = road.node(std::size_t(nx)).pos;
                        const int nx2 = road.successor(nx, road.node(std::size_t(nx)).dir);
                        if (nx2 >= 0) target = target + (road.node(std::size_t(nx2)).pos - target) * 0.4f;
                    }
                }
                in = lane_drive(pos, yaw, target, cruise_speed_);
                for (const Vec3& b : blockers) {
                    const Vec3 d = b - pos;
                    if (dot(d, fwd) > 0 && length(d) < 14.0f) {
                        in.gas = 0;
                        in.brake = 0.8f;
                        break;
                    }
                }
                break;
            }
            case AiRole::Fleeing: {
                if (traffic) {
                    in = drive_road_target(*traffic, pos, yaw, traffic->speed);
                    break;
                }
                // Run away from the player along the lanes.
                Vec3 target = pos + (pos - player_pos);
                if (node >= 0 && !road.empty()) {
                    const int nx = road.successor(node, fwd);
                    Vec3 away = road.node(std::size_t(node)).pos - player_pos;
                    away[1] = 0;
                    target = pos + away * 0.1f + fwd * 15.0f;
                    if (nx >= 0) {
                        const Vec3 cand = road.node(std::size_t(nx)).pos - player_pos;
                        if (length(cand) > length(away)) target = road.node(std::size_t(nx)).pos;
                    }
                }
                in = lane_drive(pos, yaw, target, cruise_speed_ + 8.0f);
                break;
            }
            case AiRole::Pursuer: {
                // Chase + ram (DoAttackMode); fire when roughly behind/in front in range.
                const Vec3 lead = player_pos + player_vel * 0.5f;
                in = traffic ? drive_road_target(*traffic, pos, yaw, traffic->speed)
                             : lane_drive(pos, yaw, lead, cruise_speed_ + 14.0f);
                aim = player_pos;
                fire_range = scripted_turret ? 45.0f : 55.0f;
                const float dist = length(player_pos - pos);
                if (dist < 6.0f) ev.rammed_player = true;
                break;
            }
            case AiRole::Heli: break;  // handled by the kinematic branch above
        }
    }

    if (dyn_ == AiDynamics::Car) {
        if (weapons_.boost_now()) in.gas = 1.0f;  // EnableRocketBoost throttle
        if (!scripted_turret) vehicle_->step(in, collision);
    } else if (dyn_ == AiDynamics::Sled) {
        sled_->step(in, collision);
    } else if (dyn_ == AiDynamics::Sub) {
        // Depth-aware pursuit: steer toward the mark, planes toward its depth.
        Vec3 mark = aim;
        if (role_ == AiRole::Traffic && node >= 0 && !road.empty())
            mark = road.node(std::size_t(node)).pos;  // swim paths run at depth
        const float want_yaw = yaw_of_forward(mark - pos);
        const float depth_err = std::clamp((pos[1] - mark[1]) * 0.3f, -1.0f, 1.0f);
        const FlightInput fi{std::clamp(angle_diff(yaw, want_yaw) * 2.0f, -1.0f, 1.0f), depth_err, 1.0f, 0.0f};
        sub_->step(held ? FlightInput{} : fi, collision, true);
    }

    // Return fire (FireBullets/Missiles/Rockets with accuracy-scaled aim).
    fire_timer_ -= kTickDt;
    const bool upright = !vehicle_ || vehicle_->body().axes().up[1] > 0.5f;
    if (fire_range > 0 && fire_timer_ <= 0 && !held && smoke_blind_ <= 0 && upright) {
        const Vec3 to = aim - pos;
        const float dist = length(to);
        if (dist < fire_range && dist > 4.0f &&
            (scripted_turret || dot(to * (1.0f / dist), fwd) > 0.65f)) {
            // Line of sight: no shooting through hills/buildings.
            SegmentHit blocked;
            if (collision.segment_hit(pos + Vec3{0, 1.0f, 0}, aim, blocked) &&
                blocked.t * dist < dist - 3.0f) {
                fire_timer_ = 1.0f;
                return ev;
            }
            const Vec3 dir = to * (1.0f / dist);
            const Vec3 muzzle = pos + dir * 3.0f + Vec3{0, 1.0f, 0};
            if (weapons_.spec().machine_guns) {
                if (weapons_.fire_primary(now, muzzle, dir, 1.0f - accuracy_, sfx)) ++ev.shots_fired;
                // Accuracy roll: some bursts chip the player (mission applies 2 hp).
                if (dist < 45.0f && nf::game_rng().frand(1.0f) < accuracy_ * 0.5f) ev.mg_hit = true;
            }
            if (!weapons_.secondaries().empty() && dist < 50.0f && dist > 10.0f) {
                if (weapons_.fire_secondary(now, muzzle, dir, false, projectiles, sfx)) ++ev.shots_fired;
            }
            fire_timer_ = 2.5f + (1.0f - accuracy_) * 3.0f;
        }
    }
    (void)zones;
    return ev;
}

}  // namespace nf::driving
