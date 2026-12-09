#include "driving/mission.hpp"

#include <algorithm>
#include <cmath>

#include "driving/pad_controls.hpp"

namespace nf::driving {
namespace {

constexpr Vec3 kTurret{-2256.0f, -588.1f, -2327.0f};
constexpr Vec3 kTurretEye{-2255.3f, -582.0f, -2326.4f};
constexpr Vec3 kSubAnchor{-2198.17f, -601.93f, -2292.18f};
constexpr float kFlightFps = 30.0f;

Vec3 position_of(const Mat4& pose) { return {pose[12], pose[13], pose[14]}; }

Vec3 unit(const Vec3& v) {
    return v * (1.0f / std::max(length(v), 0.001f));
}

Vec3 aim_direction(float yaw, float pitch) {
    return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}

Mat4 moving_pose(const Vec3& p, const Vec3& direction, const Vec3& bank = {0, 1, 0}) {
    const Vec3 forward = unit(direction);
    const Vec3 right = unit(cross(bank, forward));
    const Vec3 up = cross(forward, right);
    return {right[0], right[1], right[2], 0, up[0], up[1], up[2], 0,
            forward[0], forward[1], forward[2], 0, p[0], p[1], p[2], 1};
}

float closest_on_segment(const Vec3& start, const Vec3& end, const Vec3& point) {
    const Vec3 d = end - start;
    return dot(point - start, d) / std::max(dot(d, d), 0.0001f);
}

}  // namespace

void Mission::load_island_finale(int difficulty) {
    auto& scene = island_finale_.emplace();
    constexpr std::array scales{0.65f, 0.85f, 1.0f};
    scene.player_damage_scale = scales[std::clamp(difficulty, 0, 2)];
    for (auto& actor : ai_) actor.active = false;

    const auto path = [&](std::string_view name) { return ScenePath::load(level_.carp(), name); };
    const auto actor = [&](int slot, float time, float health, float radius, std::string_view route = {}) {
        const auto row = std::ranges::find(ai_, slot, &AiCar::roster_slot);
        if (row == ai_.end()) return;
        IslandFinale::Target target;
        target.actor = int(row - ai_.begin());
        target.position = row->driver->position();
        target.activation = time;
        target.radius = radius;
        target.health = health;
        if (!route.empty()) target.path = path(route);
        scene.targets.push_back(std::move(target));
    };
    const auto prop = [&](int index, float time, float health, float radius, const Vec3& point) {
        IslandFinale::Target target;
        target.position = point;
        target.prop = index;
        target.activation = time;
        target.radius = radius;
        target.health = health;
        scene.targets.push_back(std::move(target));
    };
    if (island_flight()) {
        for (std::string_view name : {"path_BondMaster01", "path_BondMaster02", "path_BondMaster03",
                                      "path_BondMaster04", "path_BondMaster05"})
            scene.route.push_back(path(name));
        scene.crash_path = path("path_ULEndCrash");
        scene.crash_camera = path("path_ULCrashCamera01");
        scene.crash_camera_far = path("path_ULCrashCamera02");
        constexpr std::array<Vec3, 10> targets{{
            {-56, -212, -770}, {25, -267, -1124}, {-16.5f, -199, -1340}, {-179, -266, -1294},
            {-447, -273, -1235}, {-740, -236, -977}, {-791, -243, -1133}, {-759, -243, -1165},
            {-1903, -541, -1500}, {-2128, -425, -1862},
        }};
        constexpr std::array<float, 10> times{1, 12, 18, 23, 30, 41, 43, 43, 164, 188};
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const bool sentinel = i == 2 || i == 5 || i == 9;
            const bool bridge = i == 0 || i == 4 || i == 6 || i == 7;
            prop(int(i), times[i], sentinel ? 110 : 55, bridge ? (i == 0 ? 58.0f : 26.0f) : 9.0f, targets[i]);
        }
        for (int slot : {0, 1, 12, 23, 31}) actor(slot, 2, 72, 4);
        for (int slot : {11, 13, 14}) actor(slot, 29, 100, 5);
        for (int slot : {4, 5, 6, 26, 27}) actor(slot, 42, 100, 5);
        actor(33, 46, 140, 8, "path_EnemyUL01");
        actor(3, 46, 140, 8, "path_EnemyUL02");
        actor(15, 72, 140, 8, "path_EnemyUL03");
        for (int slot : {16, 17, 18, 19}) actor(slot, 91, 90, 7);
        actor(20, 95, 140, 8, "path_EnemyUL04");
        actor(24, 117, 140, 8, "path_EnemyUL06");
        actor(21, 128, 140, 8, "path_EnemyUL07");
        actor(22, 146, 140, 8, "path_EnemyUL08");
        actor(25, 169, 90, 7, "path_LowBoat01");
        objective_ = "Destroy the primary access bridge";
        descent_radio("jex2_r_m_10.asf", {}, 5.0f);
        scene.aim_pitch = -0.04f;
    } else {
        scene.pulse = true;
        scene.sub_path = path("path_(JC_sub)");
        scene.aim_yaw = 1.14f;
        scene.aim_pitch = -0.02f;
        session_.place_at_start(kTurret, scene.aim_yaw);
        prop(0, 0, 28, 3, {-2275.0f, -588.5f, -2268.3f});
        prop(1, 0, 255, 18, kSubAnchor);
        prop(2, 0, 75, 4, kSubAnchor);
        actor(27, 0, 85, 4);
        actor(28, 18, 85, 4);
        actor(37, 62, 85, 4);
        actor(38, 8, 68, 8, "path_LCO_UL501");
        actor(42, 8, 68, 8, "path_LCO_UL505");
        actor(19, 30, 68, 8, "path_ROO_UL501");
        actor(20, 30, 68, 8, "path_ROO_UL503");
        actor(21, 30, 68, 8, "path_ROO_UL505");
        actor(11, 48, 68, 8, "path_RFO_UL501");
        actor(14, 48, 68, 8, "path_RFO_UL505");
        objective_ = "Defend the turret";
        descent_radio("jex3_r_bond_1.asf", {}, 4.0f);
    }
    hud_.objective = objective_;
}

bool Mission::island_finale_cinematic() const {
    return island_finale_ && island_finale_->ending >= 0.0f;
}

std::string_view Mission::next_island_section() const {
    if (state_ != MissionState::SectionComplete) return {};
    if (level_.desc().viv == "MIS13A") return "jungle2";
    if (island_flight()) return "jungle3";
    return {};
}

int Mission::island_finale_shots() const { return island_finale_ ? island_finale_->shots : 0; }
int Mission::island_finale_hits() const { return island_finale_ ? island_finale_->hits : 0; }
int Mission::island_finale_kills() const { return island_finale_ ? island_finale_->kills : 0; }

std::optional<Mat4> Mission::island_finale_actor_pose(std::size_t index) const {
    if (!island_finale_) return std::nullopt;
    const auto& targets = island_finale_->targets;
    const auto row = std::ranges::find(targets, int(index), &IslandFinale::Target::actor);
    if (row == targets.end() || !row->active || row->health <= 0.0f) return std::nullopt;
    if (row->path) {
        const auto& path = *row->path;
        const Vec3 delta = position_of(path.pose(row->last_frame + 1)) - position_of(path.pose(row->last_frame - 1));
        if (length(delta) > 0.001f) return moving_pose(row->position, delta);
    }
    auto pose = ai_[index].driver->body_matrix();
    pose[12] = row->position[0]; pose[13] = row->position[1]; pose[14] = row->position[2];
    return pose;
}

std::optional<Mat4> Mission::island_finale_prop_pose(std::size_t index) const {
    if (!island_finale_) return std::nullopt;
    const auto& scene = *island_finale_;
    const auto item = std::ranges::find(scene.targets, int(index), &IslandFinale::Target::prop);
    if (item == scene.targets.end()) return identity();
    if (!item->active && !island_flight() && index != 0) return std::nullopt;
    if (item->health <= 0.0f) {
        const float t = hud_.time_s - item->killed_at;
        if (t >= 1.35f || (!island_flight() && index == 2)) return std::nullopt;
        auto pose = identity();
        pose[13] = -14.0f * t * t;
        if (!island_flight() && index == 1) pose[13] += 8.5f;
        return pose;
    }
    if (island_flight()) {
        auto pose = identity();
        if (index == 2 || index == 5 || index == 9)
            pose[13] = -8.5f * (1.0f - std::clamp((hud_.time_s - item->activation) / 1.45f, 0.0f, 1.0f));
        return pose;
    }
    if (index == 0) return identity();
    if (index == 1) return scene.sub_path->relative_pose((hud_.time_s - scene.sub_since) * kFlightFps);
    auto pose = identity();
    pose[13] = -3.0f * (1.0f - std::clamp(hud_.time_s - scene.sub_since - 2.0f, 0.0f, 1.0f));
    return pose;
}

std::optional<Mat4> Mission::island_finale_player_pose() const {
    if (!island_finale_) return std::nullopt;
    if (island_flight()) return island_finale_->aircraft;
    return moving_pose(kTurret, aim_direction(island_finale_->aim_yaw, 0.0f));
}

std::optional<Vec3> Mission::island_finale_lock_position() const {
    if (!island_finale_ || island_finale_->locked < 0) return std::nullopt;
    return island_finale_->targets[std::size_t(island_finale_->locked)].position;
}

void Mission::tick_island_finale(const PadState& pad) {
    auto& scene = *island_finale_;
    const bool flight = island_flight();
    const float now = float(ticks_++) * kTickDt;
    hud_.time_s = now;
    hud_.message_timer = std::max(0.0f, hud_.message_timer - kTickDt);
    hud_.radio_timer = std::max(0.0f, hud_.radio_timer - kTickDt);
    fire_pad_.push(pad);
    const auto& collision = session_.collision();

    if (scene.ending >= 0.0f) {
        const float time = now - scene.ending;
        if (flight) {
            const auto& crash = *scene.crash_path;
            const float frame = std::min(crash.end_frame(), time * kFlightFps);
            const Vec3 p = position_of(crash.pose(frame));
            const Vec3 tangent = position_of(crash.pose(frame + 1)) - position_of(crash.pose(frame - 1));
            if (length(tangent) > 0.001f) scene.aircraft = moving_pose(p, tangent);
            const auto& camera = time < 2.0f ? *scene.crash_camera : *scene.crash_camera_far;
            const Vec3 eye = position_of(camera.pose((time < 2.0f ? time : time - 2.0f) * kFlightFps));
            island_camera_ = CameraPose{eye, p};
            if (frame >= crash.end_frame() || (time > 1.0f && fire_pad_.pressed(kPadCross)))
                state_ = MissionState::SectionComplete;
        } else if (time >= 2.2f) {
            state_ = MissionState::Won;
            banner_ = "MISSION COMPLETE";
            hud_.banner = banner_;
            hud_.won = true;
        }
        return;
    }

    Vec3 platform = kTurretEye, heading{0, 0, 1}, bank{0, 1, 0};
    if (flight) {
        const auto& path = scene.route[scene.segment];
        const Mat4 pose = path.pose(scene.frame);
        platform = position_of(pose);
        // The authored plane splines use local X for the flight direction.
        heading = {pose[0], pose[1], pose[2]};
        bank = {pose[4], pose[5], pose[6]};
        scene.aircraft = moving_pose(platform, heading, bank);
        scene.frame += kFlightFps * kTickDt;
        const bool reached_harbor = scene.segment + 1 == scene.route.size() &&
            length(platform - scene.crash_path->positions.front().value) < 12.0f;
        if (reached_harbor || scene.frame >= path.end_frame()) {
            if (scene.segment + 1 < scene.route.size()) {
                ++scene.segment;
                scene.frame = 0;
            } else if (scene.targets.front().health > 0.0f || scene.targets[9].health > 0.0f) {
                state_ = MissionState::Lost;
                hud_.lost = true;
                banner_ = scene.targets.front().health > 0.0f
                    ? "MISSION FAILED - primary access bridge still intact" : "MISSION FAILED - final Sentinel still active";
                hud_.banner = banner_;
                return;
            } else {
                scene.ending = now;
                scene.locked = -1;
                projectiles_.clear();
                sfx_.push_back({"SFX_ExplosionTrans", platform, 0.85f});
                return;
            }
        }
    } else if (scene.sub_since < 0.0f && now >= 74.0f) {
        scene.sub_since = now;
        objective_ = "Destroy the submarine";
        descent_radio("jex3_r_alu_1.asf", {}, 5.0f);
        sfx_.push_back({"SFX_jex3_nsubsurface.ptc", kSubAnchor, 1.0f});
    }

    // The player aims independently of Alura. The harbor mount can traverse a full circle.
    const float sx = pad_stick_axis(pad.rx != 128 ? pad.rx : pad.lx);
    const float sy = pad_stick_axis(pad.ry != 128 ? pad.ry : pad.ly);
    scene.aim_yaw += sx * kTickDt * 1.8f - pad.mouse.yaw;
    scene.aim_pitch = std::clamp(scene.aim_pitch - sy * kTickDt * 1.45f + pad.mouse.pitch, -1.14f, 1.0f);
    scene.aim_yaw = flight ? std::clamp(scene.aim_yaw, -1.42f, 1.42f)
                           : std::remainder(scene.aim_yaw, 6.283185307f);
    const float base_yaw = flight ? std::atan2(heading[0], heading[2]) : 0.0f;
    const float pitch = scene.aim_pitch + (flight ? std::asin(std::clamp(heading[1], -0.78f, 0.78f)) : 0.0f);
    const Vec3 aim = aim_direction(scene.aim_yaw + base_yaw, std::clamp(pitch, -1.45f, 1.42f));
    constexpr std::pair<float, std::string_view> flight_radio[] = {
        {6.0f, "jex2_r_m_12.asf"}, {31.0f, "jex2_r_alu_4b.asf"},
        {49.0f, "jex2_r_alu_6a.asf"}, {95.0f, "jex2_r_alu_11a.asf"}, {161.0f, "jex2_r_alu_37.asf"},
    };
    if (flight && scene.next_radio < int(std::size(flight_radio)) && now >= flight_radio[scene.next_radio].first)
        descent_radio(flight_radio[scene.next_radio++].second, {}, 5.0f);
    const Vec3 eye = platform + (flight ? bank * 0.86f : Vec3{});
    island_camera_ = CameraPose{eye, eye + aim * 50.0f, bank};
    island_camera_->fovy = 0.88f;

    for (auto& t : scene.targets) {
        if (t.health <= 0.0f || now < t.activation) continue;
        if (!flight && (t.prop == 1 || t.prop == 2)) {
            if (scene.sub_since < 0.0f || (t.prop == 2 && now - scene.sub_since < 2.0f)) continue;
            const Vec3 pivot = position_of(scene.sub_path->pose((now - scene.sub_since) * kFlightFps));
            t.position = t.prop == 1 ? pivot + Vec3{0, 1.0f, -8.0f}
                                     : Vec3{-2198.14f, -589.4f, -2316.61f};
        }
        t.active = true;
        if (t.path) {
            float frame = (now - t.activation) * kFlightFps;
            const float end = t.path->end_frame();
            if (end > 1.0f && frame >= end) {
                if (!flight) { t.active = false; continue; }
                frame = std::fmod(frame, end);
            }
            t.last_frame = frame;
            t.position = position_of(t.path->pose(frame));
        } else if (t.actor >= 0) {
            const auto& car = ai_[std::size_t(t.actor)];
            if (!flight || car.car == "jungle_hench" || car.car == "jungle_bombvan") {
                // Follow the local road out of the garage or over the bridge using its start heading.
                const Vec3 start = car.driver->position();
                const Vec3 f = car.driver->forward();
                const float travel = std::min(flight ? 45.0f : 23.0f, (now - t.activation) * (flight ? 7.0f : 4.5f));
                const Vec3 pos = start + f * travel;
                GroundHit g;
                if (collision.ground_below(pos + Vec3{0, 5, 0}, g) && std::abs(g.point[1] - start[1]) < 4.0f &&
                    (flight || g.point[1] > -592.0f))
                    t.position = {pos[0], g.point[1] + 0.4f, pos[2]};
            }
        }
    }

    const bool switched = fire_pad_.pressed(kPadR2) || fire_pad_.pressed(kPadL1) ||
                          fire_pad_.pressed(kPadTriangle);
    if (switched) scene.pulse = !scene.pulse;
    const bool missile = flight && !scene.pulse;
    const bool cannon = !flight && !scene.pulse;
    int& ammunition = scene.pulse ? scene.pulse_rounds : flight ? scene.missiles : scene.shells;
    scene.locked = -1;
    float lock_score = 0.0f;
    for (std::size_t i = 0; i < scene.targets.size(); ++i) {
        const auto& t = scene.targets[i];
        if (!t.active || t.health <= 0.0f) continue;
        const Vec3 to = t.position - eye;
        const float range = length(to);
        const float cone = missile ? 0.940f : flight || scene.pulse ? 0.992f : 0.982f;
        const float angle = dot(unit(to), aim);
        if (angle < cone || range > (flight ? 790.0f : 820.0f)) continue;
        SegmentHit hit;
        if (collision.segment_hit(eye, t.position, hit) && length(hit.point - t.position) > t.radius) continue;
        const float score = (angle - cone) * 10.0f + (1.0f - range / 820.0f) * 0.22f;
        if (score > lock_score) { scene.locked = int(i); lock_score = score; }
    }

    if (pad.held(kPadR1) && now >= scene.next_shot && ammunition > 0) {
        const int count = missile ? std::min(2, ammunition) : 1;
        const Vec3 right = unit(cross(Vec3{0, 1, 0}, aim));
        for (int n = 0; n < count; ++n) {
            const Vec3 muzzle = eye + aim * 1.6f + (missile ? right * (n == 0 ? -1.16f : 1.16f) : Vec3{});
            Projectile round;
            round.pos = muzzle;
            round.vel = aim * (missile ? 270.0f : cannon ? 520.0f : 650.0f);
            round.life = missile ? 4.0f : 2.0f;
            round.damage = missile ? 29.0f : cannon ? 85.0f : 12.0f;
            round.kind = missile ? SecondaryKind::Missiles : cannon ? SecondaryKind::Cannon : SecondaryKind::None;
            round.from_player = true;
            round.lock_target = scene.locked;
            projectiles_.push_back(round);
        }
        ammunition -= count;
        scene.shots += count;
        scene.next_shot = now + (missile ? 0.55f : cannon ? 0.76f : 0.105f);
        const char* sound = missile ? "SFX_jex2_UmissileTrans.ptc" : cannon ? "SFX_jex3_CannonFire.ptc"
            : flight ? "SFX_jex2_UmntmachFire.ptc" : "SFX_jex3_HMachGun2";
        sfx_.push_back({sound, eye, 0.84f});
    }

    const auto destroy = [&](IslandFinale::Target& t) {
        if (t.killed_at >= 0.0f) return;
        t.killed_at = now;
        t.health = 0.0f;
        ++scene.kills;
        sfx_.push_back({"SFX_ExplosionTrans", t.position, 1.0f});
        if (t.prop >= 0)
            session_.set_track_instance_enabled(level_.island_finale_meshes()[std::size_t(t.prop)].instance, false);
    };
    for (auto& shot : projectiles_) {
        shot.life -= kTickDt;
        if (shot.life <= 0.0f) continue;
        if (shot.lock_target >= 0) {
            const auto& target = scene.targets[std::size_t(shot.lock_target)];
            if (target.active && target.health > 0.0f) {
                const float speed = length(shot.vel);
                const Vec3 desired = unit(target.position - shot.pos);
                shot.vel = unit(unit(shot.vel) * 0.76f + desired * 0.24f) * speed;
            }
        }
        const Vec3 next = shot.pos + shot.vel * kTickDt;
        SegmentHit surface;
        const bool wall = collision.segment_hit(shot.pos, next, surface);
        const Vec3 end = wall ? surface.point : next;
        if (!shot.from_player) {
            const float t = std::clamp(closest_on_segment(shot.pos, end, eye), 0.0f, 1.0f);
            if (length(eye - (shot.pos + (end - shot.pos) * t)) < (flight ? 4.0f : 5.0f)) {
                damage_player(shot.damage, 0, "Enemy fire");
                shot.life = 0.0f;
            }
            if (wall) shot.life = 0.0f;
            shot.pos = end;
            continue;
        }
        int impact = -1;
        float closest = 2.0f;
        for (std::size_t i = 0; i < scene.targets.size(); ++i) {
            const auto& t = scene.targets[i];
            if (t.health <= 0.0f || !t.active) continue;
            const float f = closest_on_segment(shot.pos, end, t.position);
            const float radius = t.radius + (shot.kind == SecondaryKind::Missiles ? 2.0f : 0.0f);
            if (f < 0.0f || f > 1.28f || length(t.position - (shot.pos + (end - shot.pos) * std::min(f, 1.0f))) > radius)
                continue;
            const float priority = f - (shot.lock_target == int(i) ? 0.65f : 0.0f);
            if (priority < closest) { impact = int(i); closest = priority; }
        }
        if (impact >= 0) {
            auto& t = scene.targets[std::size_t(impact)];
            ++scene.hits;
            t.health -= shot.damage;
            if (t.health <= 0.0f) {
                destroy(t);
                if (flight && t.prop == 1 && shot.kind == SecondaryKind::Missiles) {
                    scene.token_spawned = true;
                    scene.token_position = t.position + Vec3{0, 38.0f, 0};
                    pickups_.push_back({scene.token_position, "bonus", 0});
                }
                if (flight) {
                    auto& bridge = scene.targets.front();
                    const bool convoy = t.actor >= 0 && length(t.position - bridge.position) < bridge.radius;
                    if (t.prop == 0 || (convoy && shot.kind == SecondaryKind::Missiles)) {
                        destroy(bridge);
                        for (auto& car : scene.targets)
                            if (car.actor >= 0 && length(car.position - bridge.position) < 72.0f) destroy(car);
                    }
                }
                if (flight && (t.prop == 6 || t.prop == 7))
                    for (auto& other : scene.targets)
                        if (other.prop == 6 || other.prop == 7 ||
                            (other.actor >= 0 && length(other.position - t.position) < 50.0f))
                            destroy(other);
                if (!flight && t.prop == 0) {
                    for (auto& car : scene.targets)
                        if (car.actor >= 0 && ai_[std::size_t(car.actor)].roster_slot == 27 &&
                            length(car.position - t.position) < 45.0f) destroy(car);
                }
                if (!flight && t.prop == 2 && shot.kind == SecondaryKind::Cannon) destroy(scene.targets[1]);
            }
        }
        shot.pos = end;
        if (wall || impact >= 0) shot.life = 0.0f;
    }
    std::erase_if(projectiles_, [](const auto& shot) { return shot.life <= 0.0f; });

    if (scene.token_spawned && !scene.token_claimed && length(platform - scene.token_position) < 34.0f) {
        scene.token_claimed = true;
        pickups_.clear();
        ++hud_.bond_tokens;
        message("007 token collected", 2.0f);
        sfx_.push_back({"007logo.asf", platform, 1.0f});
    }
    if (flight && scene.targets.front().health <= 0.0f)
        objective_ = scene.targets[9].health > 0.0f
            ? (now < 165.0f ? "Fight through the canyon" : "Destroy the final Sentinel") : "Escape to the harbor";
    if (!flight && scene.targets[1].health <= 0.0f) {
        scene.ending = now;
        scene.locked = -1;
        projectiles_.clear();
        sfx_.push_back({"SFX_jex3_NukeSubExplo.ptc", scene.targets[1].position, 1.0f});
    }

    // Short enemy attack windows while a visible target is in range.
    if (now >= scene.next_enemy_shot && scene.ending < 0.0f) {
        scene.next_enemy_shot = now + (flight ? 2.15f : 2.7f);
        for (const auto& t : scene.targets) {
            if (!t.active || t.health <= 0.0f || length(t.position - eye) > (flight ? 155.0f : 185.0f) ||
                (t.prop >= 0 && (flight ? t.prop == 0 || t.prop == 4 || t.prop == 6 || t.prop == 7 : t.prop != 1))) continue;
            SegmentHit hit;
            if (collision.segment_hit(t.position, eye, hit) && hit.t > 0.12f && hit.t < 0.98f) continue;
            const bool sub = !flight && t.prop == 1;
            const Vec3 direction = unit(eye - t.position);
            Projectile round;
            round.pos = t.position + direction * (sub ? 6.0f : 2.0f);
            round.vel = direction * (sub ? 115.0f : 390.0f);
            round.damage = (sub ? 8.0f : 2.4f) * scene.player_damage_scale;
            round.life = 2.0f;
            round.kind = sub ? SecondaryKind::Missiles : SecondaryKind::None;
            projectiles_.push_back(round);
            sfx_.push_back({sub ? "SFX_jex3_RocketFire" : "SFX_HeliMachGun", t.position, 0.52f});
            break;
        }
    }
    hud_.objective = objective_;
    hud_.damage01 = 1.0f - player_weapons_.health() / player_weapons_.max_health();
    hud_.secondary = scene.pulse ? SecondaryKind::None : flight ? SecondaryKind::Missiles : SecondaryKind::Cannon;
    hud_.secondary_ammo = ammunition;
    hud_.machine_gun_selected = scene.pulse;
}

}  // namespace nf::driving
