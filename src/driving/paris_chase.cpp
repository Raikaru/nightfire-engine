#include "driving/mission.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

#include "driving/paris_audio.hpp"

namespace nf::driving {
namespace {

constexpr int kTicksPerSecond = 60;
constexpr int kChaseSeconds = 300;  // el688 starts timer 3 at 300 s.
constexpr int kBombVanSlot = 1;
constexpr int kVanStart = 667;
constexpr int kFinalPursuit = 733;
constexpr int kSmokeRadio = 707;
constexpr int kEmpRadio = 744;
constexpr int kSplashElement = 664;
// 280 authored keys fit the 4.9-second splashtruck soundtrack at 60 Hz.
constexpr float kSceneFramesPerSecond = 60.0f;
constexpr int kBridgeTicks = 280;
constexpr Vec3 kBridgeLanding{-1142.7f, -6.3f, -1609.0f};

struct ActorCue { int element; int slot; AiRole role; bool visible = true; };
constexpr ActorCue kActors[] = {
    {628, 2, AiRole::Pursuer, false},
    {628, 24, AiRole::Pursuer, false},
    {693, 21, AiRole::Parked},
    {691, 22, AiRole::Fleeing},
    {694, 22, AiRole::Fleeing, false},
    {680, 15, AiRole::Pursuer},
    {680, 18, AiRole::Pursuer},
    {680, 19, AiRole::Pursuer},
    {682, 20, AiRole::Fleeing},
    {745, 20, AiRole::Fleeing, false},
    {745, 0, AiRole::Pursuer},
};

// The main bomb van's authored AIEl spawn is next to rn304. These connected
// road keys lead to the scripted stunt's opening position.
constexpr std::size_t kVanRoad[] = {
    304, 305, 306, 307, 308, 309, 310, 311, 312, 313, 314, 315, 316,
    317, 318, 319, 320, 321, 322, 323, 324, 325, 326, 327, 328,
};

float yaw_toward(const Vec3& from, const Vec3& to) {
    return std::atan2(to[0] - from[0], to[2] - from[2]);
}

float lane_progress(const Vec3& position, const Vec3& start, const Vec3& end) {
    const Vec3 span = end - start;
    return std::clamp(dot(position - start, span) / dot(span, span), 0.0f, 1.0f);
}

float road_distance(const Vec3& a, const Vec3& b) {
    const Vec3 offset = a - b;
    return length({offset[0], 2.5f * offset[1], offset[2]});
}

bool road_supports(const TrackCollision& world, const Vec3& from, const Vec3& to) {
    const Vec3 span = to - from;
    const int samples = std::max(1, int(std::ceil(length(span) / 5.0f)));
    for (int i = 0; i <= samples; ++i) {
        const Vec3 point = from + span * (float(i) / float(samples));
        GroundHit hit;
        if (!world.ground_below(point + Vec3{0, 1.5f, 0}, hit) ||
            std::abs(hit.point[1] - point[1]) > 1.5f || hit.normal[1] < 0.8f)
            return false;
    }
    return true;
}

}  // namespace

void Mission::build_paris_lanes() {
    // Ordinary rs records contain two world endpoints. The controller/path
    // records also tagged rs start with pairs of small integer lane ids.
    // Keep the public streets and validate their grade against track collision.
    const auto& world = session_.collision();
    for (const auto& lane : data_.road) {
        const Vec3 span = lane.b - lane.a;
        const float distance = length(span);
        if (lane.a[0] >= 0 && lane.a[0] <= 8 && lane.a[1] >= 0 && lane.a[1] <= 8 &&
            lane.a[0] == std::floor(lane.a[0]) && lane.a[1] == std::floor(lane.a[1])) continue;
        if (!(distance >= 0.7f && distance <= 100.0f) ||
            std::abs(span[1]) > 0.25f * distance || !road_supports(world, lane.a, lane.b)) continue;
        const Vec3 heading = vnormalized({span[0], 0, span[2]});
        paris_lanes_.push_back({lane.a, lane.b, heading, distance, {}, {}});
        paris_lanes_.push_back({lane.b, lane.a, heading * -1.0f, distance, {}, {}});
    }
    for (auto& lane : paris_lanes_) {
        const int from = int(&lane - paris_lanes_.data());
        for (auto& next : paris_lanes_) {
            const int to = int(&next - paris_lanes_.data());
            if (from == to || (from ^ 1) == to || dot(lane.heading, next.heading) < -0.55f) continue;
            const Vec3 offset = next.start - lane.end;
            const float gap = length(offset);
            if (gap > 13.0f || std::abs(offset[1]) > 1.2f) continue;
            if (gap > 1.0f) {
                const Vec3 join = offset * (1.0f / gap);
                if (dot(join, lane.heading) < -0.2f || dot(join, next.heading) < -0.2f ||
                    !road_supports(world, lane.end, next.start))
                    continue;
                SegmentHit hit;
                const Vec3 height{0, 1.1f, 0};
                if (world.segment_hit(lane.end + height, next.start + height, hit)) continue;
            }
            lane.next.push_back(to);
            next.previous.push_back(from);
        }
    }
}

bool Mission::place_paris_traffic(AiCar& actor, int index) const {
    // Seed traffic around the authored streets from the chase start to
    // the quay exits. The lanes below choose its exact position and heading.
    constexpr std::size_t anchors[] = {
        648, 650, 109, 95, 103, 106, 108, 110, 111, 72,
        51, 62, 66, 301, 25, 29, 307, 314, 319, 322,
    };
    const auto anchor = anchors[std::size_t(index) % std::size(anchors)];
    if (anchor >= data_.route.size()) return false;
    const Vec3 point = data_.route[anchor];
    float best = 24.0f;
    Vec3 position{};
    for (std::size_t i = index % 2; i < paris_lanes_.size(); i += 2) {
        const auto& lane = paris_lanes_[i];
        const float t = std::clamp(lane_progress(point, lane.start, lane.end), 0.12f, 0.88f);
        const Vec3 on_lane = lane.start + (lane.end - lane.start) * t;
        const float distance = road_distance(point, on_lane) + (lane.next.empty() ? 5.0f : 0.0f);
        if (distance >= best) continue;
        best = distance;
        actor.paris_lane = int(i);
        position = on_lane;
    }
    if (actor.paris_lane < 0) return false;
    const Vec3 direction = paris_lanes_[std::size_t(actor.paris_lane)].heading;
    const Vec3 offset{direction[2] * 1.4f, 0, -direction[0] * 1.4f};
    if (road_supports(session_.collision(), position, position + offset)) position += offset;
    actor.driver->reset(position, yaw_toward({}, direction), session_.collision(), true);
    return true;
}

void Mission::update_paris_pursuit_routes(const Vec3& player) {
    constexpr float unreachable = std::numeric_limits<float>::infinity();
    paris_pursuit_distance_.assign(paris_lanes_.size(), unreachable);
    std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int>>, std::greater<>> next;
    float closest = 11.0f;
    int goal = -1;
    for (std::size_t i = 0; i < paris_lanes_.size(); i += 2) {
        const auto& lane = paris_lanes_[i];
        const float t = lane_progress(player, lane.start, lane.end);
        const float distance = road_distance(player, lane.start + (lane.end - lane.start) * t);
        if (distance < closest) {
            closest = distance;
            goal = int(i);
        }
    }
    if (goal < 0) return;
    for (const int i : {goal, goal ^ 1}) {
        paris_pursuit_distance_[std::size_t(i)] = 0.0f;
        next.emplace(0.0f, i);
    }
    while (!next.empty()) {
        const auto [distance, at] = next.top();
        next.pop();
        if (distance > paris_pursuit_distance_[std::size_t(at)]) continue;
        const auto& lane = paris_lanes_[std::size_t(at)];
        for (const int previous : lane.previous) {
            const auto& approach = paris_lanes_[std::size_t(previous)];
            const float turn = (1.0f - dot(approach.heading, lane.heading)) * 5.0f;
            const float cost = distance + lane.length + length(lane.start - approach.end) + turn;
            float& best = paris_pursuit_distance_[std::size_t(previous)];
            if (cost >= best) continue;
            best = cost;
            next.emplace(cost, previous);
        }
    }
}

TrafficTarget Mission::paris_lane_target(AiCar& actor, const Vec3& player) {
    Vec3 position = actor.driver->position();
    const Vec3 forward = actor.driver->forward();
    const bool pursuing = actor.driver->role() == AiRole::Pursuer;
    const auto point = [&](const ParisLane& lane) {
        return lane.start + (lane.end - lane.start) * lane_progress(position, lane.start, lane.end);
    };
    if (actor.paris_lane < 0) {
        float best = 23.0f;
        for (std::size_t i = 0; i < paris_lanes_.size(); ++i) {
            const auto& lane = paris_lanes_[i];
            const float disconnected = pursuing && !std::isfinite(paris_pursuit_distance_[i]) ? 5.0f : 0.0f;
            const float score = road_distance(position, point(lane)) +
                (1.0f - dot(lane.heading, forward)) * 5.0f + disconnected;
            if (score >= best) continue;
            best = score;
            actor.paris_lane = int(i);
        }
        if (actor.paris_lane < 0) return {position, forward, 0.0f, true};
        // Some scripted spawns sit against building panels. Set a mobile
        // actor down on the adjacent lane as its controller takes over.
        const auto& lane = paris_lanes_[std::size_t(actor.paris_lane)];
        actor.driver->reset(point(lane), yaw_toward({}, lane.heading), session_.collision(), true);
        position = actor.driver->position();
    }
    const auto choose_next = [&](const ParisLane& from) {
        float best = std::numeric_limits<float>::infinity();
        int selected = -1;
        for (const int i : from.next) {
            const auto& next = paris_lanes_[std::size_t(i)];
            float score = length(next.start - from.end) + (1.0f - dot(from.heading, next.heading)) * 8.0f;
            if (pursuing && std::isfinite(paris_pursuit_distance_[std::size_t(actor.paris_lane)])) {
                const float path = paris_pursuit_distance_[std::size_t(i)];
                if (!std::isfinite(path)) continue;
                score += path + next.length;
            }
            if (score >= best) continue;
            best = score;
            selected = i;
        }
        return selected;
    };
    const ParisLane* lane = &paris_lanes_[std::size_t(actor.paris_lane)];
    int next = choose_next(*lane);
    if (next >= 0 && length(point(*lane) - lane->end) < 2.8f) {
        const auto& outgoing = paris_lanes_[std::size_t(next)];
        if (road_distance(position, point(outgoing)) <= road_distance(position, point(*lane)) + 0.8f) {
            actor.paris_lane = next;
            lane = &outgoing;
            next = choose_next(*lane);
        }
    }
    const Vec3 center = point(*lane);
    const float off_road = road_distance(position, center);
    const auto& body = actor.driver->vehicle().body();
    if (off_road > 13.0f || body.axes().up[1] < 0.35f) actor.paris_lost_road_time += kTickDt;
    else actor.paris_lost_road_time = 0.0f;
    if (actor.paris_lost_road_time > 0.8f) {
        actor.driver->reset(center, yaw_toward({}, lane->heading), session_.collision(), true);
        actor.paris_lost_road_time = 0.0f;
    }

    const float remaining = length(lane->end - center);
    const float preview = 5.8f + std::abs(actor.driver->speed()) * 0.32f;
    Vec3 target = center + (lane->end - lane->start) * (std::min(remaining, preview) / lane->length);
    Vec3 heading = lane->heading;
    float speed = pursuing ? 17.0f : 12.0f;
    if (next >= 0 && remaining < preview) {
        const auto& outgoing = paris_lanes_[std::size_t(next)];
        const float to_next = preview - remaining;
        const float gap = length(outgoing.start - lane->end);
        const float alignment = std::clamp(dot(lane->heading, outgoing.heading), 0.0f, 1.0f);
        speed = std::lerp(4.5f, speed, alignment);
        if (to_next < gap && gap > 0.0f) {
            target = lane->end + (outgoing.start - lane->end) * (to_next / gap);
        } else {
            target = outgoing.start + (outgoing.end - outgoing.start) *
                std::clamp((to_next - gap) / outgoing.length, 0.0f, 1.0f);
            heading = outgoing.heading;
        }
    } else if (next < 0) {
        speed = std::min(speed, std::max(0.0f, (remaining - 2.2f) * 0.72f));
    }
    if (actor.roster_slot < 0) {
        const Vec3 sideways{heading[2] * 1.4f, 0, -heading[0] * 1.4f};
        if (road_supports(session_.collision(), target, target + sideways)) target += sideways;
    }
    if (pursuing && road_distance(player, center) < 4.0f && dot(player - position, lane->heading) > 0)
        speed = std::min(speed, 2.0f + length(player - position));
    return {target, lane->heading, speed, true};
}

void Mission::set_paris_actor(int slot, AiRole role, bool active) {
    const auto actor = std::ranges::find(ai_, slot, &AiCar::roster_slot);
    if (actor == ai_.end()) return;
    actor->active = active;
    actor->driver->set_role(role);
}

void Mission::start_paris_chase(DrivingCheckpoint checkpoint) {
    if (paris_chase_ || session_.kind() != PlayerKind::Car || data_.route.size() <= 644) return;
    const bool chase_opening = checkpoint == DrivingCheckpoint::ParisChase;
    std::size_t from = 644, to = 648;
    switch (checkpoint) {
        case DrivingCheckpoint::ParisRoadblock: from = 109; to = 96; break;
        case DrivingCheckpoint::ParisQuays: from = 66; to = 300; break;
        case DrivingCheckpoint::ParisFinalPursuit: from = 314; to = 315; break;
        default: break;
    }
    const Vec3 start = data_.route[from];
    paris_supported_yaw_ = yaw_toward(start, data_.route[to]);
    session_.place_at_start(start, paris_supported_yaw_);
    paris_supported_position_ = session_.player_position();
    paris_chase_ = true;
    paris_emp_available_ = checkpoint == DrivingCheckpoint::ParisFinalPursuit;
    if (!paris_emp_available_) player_weapons_.add_gadget(GadgetKind::Smoke);
    paris_bridge_crossed_ = checkpoint == DrivingCheckpoint::ParisFinalPursuit;
    paris_chase_start_ = ticks_;
    gates_.clear();
    for (auto& actor : ai_)
        if (actor.roster_slot >= 0) actor.active = false;
    if (chase_opening) {
        set_paris_actor(2, AiRole::Pursuer);
        set_paris_actor(24, AiRole::Pursuer);
    }
    for (const auto& trigger : data_.triggers) {
        if (trigger.pos[2] > start[2] + 25.0f || trigger.element == kSplashElement) continue;
        if (trigger.element == kVanStart ||
            std::ranges::find(kActors, trigger.element, &ActorCue::element) != std::end(kActors) ||
            std::ranges::find(kParisDriveRadioCues, trigger.element, &ParisRadioCue::element) !=
                std::end(kParisDriveRadioCues))
            paris_chase_triggers_.push_back(trigger);
    }
    paris_finale_camera_path_ = ScenePath::load(level_.carp(), "path_SEQ5Camera01");
    paris_finale_van_path_ = ScenePath::load(level_.carp(), "path_SEQ5STDVan");
    objective_ = paris_emp_available_ ? "Disable the bomb van with the EMP" : "Pursue the bomb van";
    hud_.objective = objective_;
    hud_.time_remaining = kChaseSeconds;
    sfx_.push_back({std::string(kParisChaseMusic), start, 1.0f});
    if (checkpoint == DrivingCheckpoint::ParisFinalPursuit) launch_paris_van(14);
}

void Mission::launch_paris_van(std::size_t route_node) {
    const auto actor = std::ranges::find(ai_, kBombVanSlot, &AiCar::roster_slot);
    if (actor == ai_.end() || actor->active) return;
    set_paris_actor(kBombVanSlot, AiRole::Traffic);
    paris_van_route_ = route_node;
    if (route_node != 0) {
        const Vec3 at = data_.route[kVanRoad[route_node]];
        const Vec3 ahead = data_.route[kVanRoad[paris_van_route_ + 1]];
        actor->driver->reset(at, yaw_toward(at, ahead), session_.collision());
    }
}

void Mission::tick_paris_van(AiCar& van) {
    std::size_t& index = paris_van_route_;
    constexpr std::size_t end = std::size(kVanRoad) - 1;
    const auto point = [&](std::size_t i) { return data_.route[kVanRoad[i]]; };
    index = std::min(index, end - 1);
    constexpr float cruise = 14.5f;
    const float speed = paris_van_disabled_at_ < 0 ? cruise
        : std::max(0.0f, cruise - 10.0f * float(ticks_ - paris_van_disabled_at_) / kTicksPerSecond);
    float segment = length(point(index + 1) - point(index));
    paris_van_distance_ += speed / kTicksPerSecond;
    while (index + 1 < end && paris_van_distance_ > segment) {
        paris_van_distance_ -= segment;
        segment = length(point(index + 2) - point(index + 1));
        ++index;
    }
    const Vec3 start = point(index), goal = point(index + 1);
    Vec3 heading = goal - start;
    heading[1] = 0.0f;
    heading = vnormalized(heading);
    const float progress = std::min(paris_van_distance_ / segment, 1.0f);
    const Vec3 position = start + (goal - start) * progress + Vec3{0.0f, 0.4f, 0.0f};
    const Vec3 velocity = heading * (index + 1 == end && progress == 1.0f ? 0.0f : speed);
    van.driver->vehicle().set_scene_pose(position, axes_from_yaw(yaw_toward(start, goal)), velocity);
}

void Mission::tick_paris_chase(const Vec3& previous) {
    const Vec3 pos = session_.player_position();
    const Vec3 step = pos - previous;
    const float step_length = dot(step, step);
    std::erase_if(paris_chase_triggers_, [&](const Trigger& trigger) {
        const float t = step_length > 1e-6f && step_length < 25.0f
            ? std::clamp(dot(trigger.pos - previous, step) / step_length, 0.0f, 1.0f) : 1.0f;
        const Vec3 delta = previous + step * t - trigger.pos;
        const float radius = std::max(17.0f, trigger.radius);
        if (dot(delta, delta) >= radius * radius) return false;
        for (const auto& cue : kActors)
            if (cue.element == trigger.element) set_paris_actor(cue.slot, cue.role, cue.visible);
        if (trigger.element == kVanStart) launch_paris_van();
        if (trigger.element == kSmokeRadio && player_weapons_.gadget_count(GadgetKind::Smoke) == 0)
            player_weapons_.add_gadget(GadgetKind::Smoke);
        if (trigger.element == kEmpRadio) paris_emp_available_ = true;
        if ((trigger.element == kEmpRadio || trigger.element == kFinalPursuit) && paris_van_disabled_at_ < 0)
            objective_ = paris_emp_available_ ? "Disable the bomb van with the EMP" : "Catch up to the bomb van";
        if (trigger.element == 692) sfx_.push_back({"SFX_truckbeep", trigger.pos, 0.9f});
        const auto radio = std::ranges::find(kParisDriveRadioCues, trigger.element, &ParisRadioCue::element);
        if (radio != std::end(kParisDriveRadioCues))
            sfx_.push_back({std::string(radio->stream), trigger.pos, 1.0f, true});
        return true;
    });

    if (pos[1] > -12.0f && session_.vehicle().wheels_in_contact() > 1) {
        paris_supported_position_ = pos;
        const Vec3 fwd = session_.player_forward();
        paris_supported_yaw_ = std::atan2(fwd[0], fwd[2]);
    }
    if (pos[1] < -27.0f)
        session_.place_at_start(paris_supported_position_, paris_supported_yaw_);

    // The bridge's authored ramps are at either end of BridgeJump2J. The
    // intermediate deck moves, so hold the original approach line and rejoin
    // on the opposite ramp after the scripted crossing.
    if (!paris_bridge_crossed_ && pos[2] < -1469.0f && pos[2] > -1500.0f &&
        std::abs(pos[0] - kBridgeLanding[0]) < 14.0f && pos[1] > -14.0f && session_.player_forward()[2] < -0.4f) {
        paris_bridge_start_ = pos;
        paris_bridge_ticks_ = 0;
        paris_bridge_crossed_ = true;
    }

    const auto van = std::ranges::find(ai_, kBombVanSlot, &AiCar::roster_slot);
    const bool van_destroyed = van != ai_.end() && van->active && !van->live();
    hud_.time_remaining = std::max(0.0f, float(kChaseSeconds) - float(ticks_ - paris_chase_start_) / kTicksPerSecond);
    if (hud_.time_remaining == 0.0f || van_destroyed) {
        state_ = MissionState::Lost;
        banner_ = van_destroyed ? "MISSION FAILED - bomb van destroyed" : "MISSION FAILED - time expired";
        return;
    }
    hud_.emp_selected = paris_emp_available_ && paris_van_disabled_at_ < 0;
    if (hud_.emp_selected && player_weapons_.gadget_ready(clock_) && player_weapons_.gadget_count(GadgetKind::Emp) == 0)
        player_weapons_.add_gadget(GadgetKind::Emp);
    hud_.gadget_emp = player_weapons_.gadget_count(GadgetKind::Emp);

    // el756 passes the objective and gives the van three seconds before the stunt.
    if (paris_van_disabled_at_ >= 0 && ticks_ - paris_van_disabled_at_ >= 3 * kTicksPerSecond) {
        paris_finale_start_ = ticks_;
        objective_ = "Bomb van intercepted";
        projectiles_.clear();
        for (auto& actor : ai_)
            if (actor.roster_slot != kBombVanSlot) actor.active = false;
    }
}

bool Mission::tick_paris_bridge() {
    if (paris_bridge_ticks_ < 0) return false;
    const float t = float(++paris_bridge_ticks_) / kBridgeTicks;
    Vec3 p = paris_bridge_start_ + (kBridgeLanding - paris_bridge_start_) * t;
    p[1] += std::sin(t * 3.14159265f) * 17.0f;
    const bool landed = paris_bridge_ticks_ == kBridgeTicks;
    Vec3 velocity = (p - session_.player_position()) * kTicksPerSecond;
    if (landed) velocity[1] = 0.0f;
    const Vec3 forward = vnormalized(velocity);
    const Vec3 right = vnormalized(cross(forward, {0, 1, 0}));
    const Vec3 up = cross(right, forward);
    const Mat4 pose{forward[0], forward[1], forward[2], 0, up[0], up[1], up[2], 0,
                    -right[0], -right[1], -right[2], 0, p[0], p[1], p[2], 1};
    session_.set_scene_car_pose(pose, velocity, landed);
    paris_chase_camera_ = CameraPose{p + Vec3{11, 5, 12}, p + Vec3{0, 0, -6}};
    if (landed) {
        paris_chase_camera_.reset();
        paris_bridge_ticks_ = -1;
        paris_supported_position_ = p;
        paris_supported_yaw_ = yaw_toward(paris_bridge_start_, kBridgeLanding);
    }
    hud_.time_s = float(++ticks_) / kTicksPerSecond;
    hud_.speed_ms = length(velocity);
    return true;
}

std::optional<Mat4> Mission::paris_van_scene_pose(const AiCar& actor) const {
    if (paris_finale_start_ < 0 || actor.roster_slot != kBombVanSlot) return std::nullopt;
    const float frame = float(ticks_ - paris_finale_start_) * kSceneFramesPerSecond / kTicksPerSecond;
    const Mat4 path = paris_finale_van_path_.pose(frame);
    // CARP paths store forward then up then negative right. Vehicle models
    // use right then up then forward.
    return Mat4{-path[8], -path[9], -path[10], 0, path[4], path[5], path[6], 0,
                path[0], path[1], path[2], 0, path[12], path[13], path[14], 1};
}

bool Mission::tick_paris_finale() {
    if (paris_finale_start_ < 0) return false;
    const int ticks = ticks_ - paris_finale_start_;
    const float frame = float(ticks) * kSceneFramesPerSecond / kTicksPerSecond;
    const Mat4 cam = paris_finale_camera_path_.pose(frame);
    const Mat4 van = paris_finale_van_path_.pose(frame);
    const Vec3 truck{van[12], van[13], van[14]};
    const Vec3 eye{cam[12], cam[13], cam[14]};
    paris_chase_camera_ = CameraPose{eye, eye + Vec3{cam[0], cam[1], cam[2]}, {cam[4], cam[5], cam[6]}};
    if (ticks == 1) sfx_.push_back({std::string(kParisSplashMix), truck, 1.0f, true});
    if (frame >= paris_finale_camera_path_.end_frame()) {
        state_ = MissionState::Won;
        banner_ = "MISSION COMPLETE";
        hud_.won = true;
        hud_.banner = banner_;
    }
    hud_.speed_ms = 0.0f;
    hud_.time_s = float(++ticks_) / kTicksPerSecond;
    return true;
}

}  // namespace nf::driving
