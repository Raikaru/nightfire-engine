#include "driving/mission.hpp"
#include "driving/pad_controls.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace nf::driving {
namespace {

constexpr int kPatrolSub = 0, kSentrySub = 1, kChaseSub = 3;
constexpr int kSiloExitOpens = 339;
constexpr int kWreckBreaksApart = 141;
constexpr int kDockHandoff = 199;
constexpr int kDockLeadTrigger = 189, kDockPlayerTrigger = 190;
constexpr int kDockPatrolController = 320;
constexpr int kDockChargeBriefing = 33;
constexpr int kAttackSubController = 378;
constexpr int kBeachHandoff = 34, kExtractionArrival = 66, kDescentSuccess = 237;
constexpr int kExtractionCameraCut = 92;
constexpr int kDockChargeInteractions[] = {52, 53, 55};
constexpr float kDt = 1.0f / 60.0f;
constexpr Vec3 kPatrolStart{346.4f, 33.3f, 451.7f};
constexpr Vec3 kPatrolVelocity{-1.71f, -0.49f, -5.40f};
constexpr float kPatrolYaw = -2.835f;
constexpr auto kAlternateWay = "Find alternate way into Drake's base";
constexpr auto kAvoidSensors = "Avoid those sensors, 007, and try the V12 Vanquish's\nremote control torpedoes.";

const Trigger* element_at(const MissionData& data, int element) {
    const auto it = std::ranges::find(data.triggers, element, &Trigger::element);
    return it == data.triggers.end() ? nullptr : &*it;
}

bool crosses(const Vec3& from, const Vec3& to, const Vec3& center, float radius) {
    const Vec3 travel = to - from;
    const float along = std::clamp(dot(center - from, travel) / std::max(dot(travel, travel), 0.0001f),
                                   0.0f, 1.0f);
    return length(from + travel * along - center) <= radius;
}

bool crosses_slab(const Trigger* slab, Vec3 from, Vec3 to, bool forward) {
    if (!slab) return false;
    const float sign = forward ? 1.0f : -1.0f;
    const float a = dot(from - slab->pos, slab->forward) * sign + slab->half[2];
    const float b = dot(to - slab->pos, slab->forward) * sign + slab->half[2];
    if (a >= 0 || b < 0) return false;
    const Vec3 entry = from + (to - from) * (-a / (b - a)) - slab->pos;
    const Vec3 up = cross(slab->forward, slab->right);
    return std::abs(dot(entry, up)) <= slab->half[1] && std::abs(dot(entry, slab->right)) <= slab->half[0];
}

bool intersects_trigger(const Trigger& trigger, const Vec3& from, const Vec3& to) {
    const Vec3 axes[] = {trigger.right, cross(trigger.forward, trigger.right), trigger.forward};
    float first = 0.0f, last = 1.0f;
    for (std::size_t i = 0; i < 3; ++i) {
        const float start = dot(from - trigger.pos, axes[i]);
        const float travel = dot(to - from, axes[i]);
        const float half = trigger.half[i];
        if (std::abs(travel) < 1e-5f) {
            if (std::abs(start) > half) return false;
            continue;
        }
        float a = (-half - start) / travel, b = (half - start) / travel;
        if (a > b) std::swap(a, b);
        first = std::max(first, a);
        last = std::min(last, b);
        if (first > last) return false;
    }
    return true;
}

// The scripted sub advances along one open-water leg and stops at its end.
// Unconstrained pursuit steers the hull into the terrain around the wreck.
bool swim_leg(AiCar& actor, const Vec3& target, float speed, const TrackCollision& collision,
              const Vec3& half_hull = {}) {
    const Vec3 pos = actor.driver->position(), delta = target - pos;
    const float distance = length(delta);
    if (distance < 0.02f) return true;
    const auto forward = actor.driver->forward();
    const float yaw = std::atan2(forward[0], forward[2]);
    const float error = std::remainder(std::atan2(delta[0], delta[2]) - yaw, 6.2831853f);
    const float turn = std::clamp(error, -kDt, kDt);
    Vec3 next = pos;
    if (std::abs(error) < 0.85f) {
        next += delta * (std::min(distance, speed * kDt) / distance);
        SegmentHit wall;
        if (collision.segment_hit(pos, next, wall)) next = pos;
    }
    const float heading = yaw + turn;
    if (half_hull[2] > 0.0f) {
        const Vec3 axis{std::sin(heading), 0, std::cos(heading)};
        const Vec3 right{axis[2], 0, -axis[0]};
        const Vec3 extent = axis * half_hull[2];
        for (const float side : {-half_hull[0], 0.0f, half_hull[0]}) {
            for (const float height : {-half_hull[1], 0.0f, half_hull[1]}) {
                const Vec3 section = next + right * side + Vec3{0, height, 0};
                SegmentHit wall;
                if (collision.segment_hit(section - extent, section + extent, wall)) return false;
            }
        }
    }
    actor.driver->reset(next, heading, collision);
    return length(target - next) < 0.02f;
}

struct LightSetup {
    Vec3 origin, aim;
    float sweep, period, radius;
};

// Start_Beam2, Start_BeamAA and Tanker_Beam world placements. Their visual
// bounds set the scale of the visible sweep and the light's detection cone.
constexpr LightSetup kLights[] = {
    {{410.55f, 80.82f, 272.00f}, {410, -19, 253}, 42, 8.0f, 8.0f},
    {{338.39f, 54.89f, 299.58f}, {334, -18, 294}, 45, 10.0f, 7.5f},
    {{361.96f, 0.51f, 301.41f}, {324, -18, 284}, 28, 7.0f, 6.5f},
};

CameraPose descent_camera(const CarpFile& carp, std::size_t index) {
    const auto* cameras = carp.find("Cams", -1);
    if (!cameras || cameras->size / 64 <= index) throw FormatError("Deep Descent camera missing");
    const auto data = carp.payload(*cameras).subspan(index * 64, 64);
    const auto axis = [&](std::size_t offset) {
        return Vec3{load<float>(data, offset), load<float>(data, offset + 4), load<float>(data, offset + 8)};
    };
    const Vec3 eye = axis(48);
    constexpr float fovx = 1.1519173f;  // Cams uses the stock 33-degree half-horizontal angle.
    return {.eye = eye, .target = eye + axis(32), .up = axis(16),
            .fovy = 2.0f * std::atan(0.75f * std::tan(fovx * 0.5f)), .fovx = fovx};
}

CameraPose scene_camera(const ScenePath& path, float frame) {
    const auto pose = path.pose(frame);
    const Vec3 eye{pose[12], pose[13], pose[14]};
    return {eye, eye + Vec3{pose[0], pose[1], pose[2]},
            {pose[4], pose[5], pose[6]}, 0.907f, 1.1519173f};
}

}  // namespace

std::span<const UnderwaterSearchlight> Mission::underwater_searchlights() const {
    if (!descent_ || descent_->stage >= DescentOpening::Stage::Minefield) return {};
    return descent_->lights;
}

std::span<const DescentMine> Mission::descent_mines() const {
    return descent_ ? std::span<const DescentMine>(descent_->mines) : std::span<const DescentMine>{};
}

bool Mission::descent_grid_online(std::size_t index) const {
    return !descent_ || descent_->grids[index] == DescentOpening::Grid::Online;
}

bool Mission::descent_grid_powered(std::size_t index) const {
    return !descent_ || descent_->grids[index] != DescentOpening::Grid::Disabled;
}

bool Mission::descent_charge_planted(std::size_t index) const {
    return descent_ && descent_->charges[index];
}

bool Mission::descent_hide_player() const {
    return descent_ && descent_->stage == DescentOpening::Stage::PatrolPass;
}

bool Mission::descent_controls_sub(const AiCar& actor) const {
    return descent_ && (actor.roster_slot == kPatrolSub || actor.roster_slot == kSentrySub ||
                        actor.roster_slot == kChaseSub || (actor.roster_slot >= 4 && actor.roster_slot <= 10) ||
                        (descent_->attack_sub_slot >= 0 && actor.roster_slot == descent_->attack_sub_slot));
}

Mat4 Mission::descent_gate_matrix(std::size_t leaf) const {
    auto pose = identity();
    if (!descent_) return pose;
    const auto& gate = descent_->gates[leaf / 2];
    const auto& track = gate.leaves[leaf % 2];
    const auto current = track.pose(gate.frame);
    for (std::size_t axis = 0; axis < 3; ++axis)
        pose[12 + axis] = current[12 + axis] - track.positions.front().value[axis];
    return pose;
}

Mat4 Mission::descent_wreck_matrix(std::size_t part) const {
    if (!descent_ || descent_->wreck_frame < 0.0f) return identity();
    return descent_->wreck_paths[part].relative_pose(descent_->wreck_frame);
}

void Mission::move_descent_gate(std::size_t index, float rate) {
    auto& gate = descent_->gates[index];
    if (gate.rate == rate || (rate > 0 && gate.frame >= gate.leaves[0].end_frame()) ||
        (rate < 0 && gate.frame <= 0)) return;
    gate.rate = rate;
    sfx_.push_back({"SFX_iap_DoorLP", gate.leaves[0].positions.front().value, .85f});
}

void Mission::tick_descent_gates() {
    for (std::size_t index = 0; index < descent_->gates.size(); ++index) {
        auto& gate = descent_->gates[index];
        if (gate.rate == 0) continue;
        const float end = gate.leaves[0].end_frame();
        gate.frame = std::clamp(gate.frame + gate.rate * kDt, 0.0f, end);
        if (gate.frame > 0 && gate.frame < end) continue;
        for (const auto leaf : kDescentGates[index].leaves)
            session_.set_track_instance_enabled(leaf, gate.frame == 0);
        gate.rate = 0;
        sfx_.push_back({"SFX_iap_DoorST", gate.leaves[0].positions.front().value, .85f});
    }
}

std::optional<CameraPose> Mission::descent_torpedo_camera() const {
    if (!descent_ || clock_ < descent_->torpedo_handoff_at) return std::nullopt;
    const auto shot = std::ranges::find(projectiles_, SecondaryKind::RemoteTorpedoes, &Projectile::kind);
    if (shot == projectiles_.end()) return std::nullopt;
    const Vec3 forward = shot->vel * (1.0f / length(shot->vel));
    const Vec3 eye = shot->pos + forward * 0.18f;
    return CameraPose{.eye = eye, .target = eye + forward, .up = {0, 1, 0}, .fovy = 0.907f,
                      .znear = .06f, .zfar = 420.0f};
}

void Mission::steer_descent_torpedo(Projectile& shot, const PadState& pad) {
    if (clock_ < descent_->torpedo_handoff_at) return;
    if (fire_pad_.pressed(kPadR1)) {
        shot.life = 0;
        return;
    }
    const float speed = length(shot.vel);
    auto& opening = *descent_;
    opening.torpedo_yaw_rate += (pad_stick_axis(pad.lx) * 1.1f - opening.torpedo_yaw_rate) * 14.0f * kDt;
    opening.torpedo_pitch_rate += (-pad_stick_axis(pad.ly) * 1.2f - opening.torpedo_pitch_rate) * 14.0f * kDt;
    const float yaw = std::atan2(shot.vel[0], shot.vel[2]) + opening.torpedo_yaw_rate * kDt;
    const float pitch = std::clamp(std::asin(std::clamp(shot.vel[1] / speed, -1.0f, 1.0f)) +
                                  opening.torpedo_pitch_rate * kDt, -1.35f, 1.35f);
    const float next_speed = std::min(45.0f, speed + 4.0f * kDt);
    shot.vel = Vec3{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)} * next_speed;
}

int Mission::descent_mine_model() const {
    return descent_ ? descent_->mine_model : -1;
}

void Mission::load_descent_opening(DrivingCheckpoint checkpoint) {
    descent_ = std::make_unique<DescentOpening>();
    auto& opening = *descent_;
    opening.mine_model = car_model("helimine");
    hud_.objective_timer = 4.0f;
    for (std::size_t i = 0; i < opening.gates.size(); ++i)
        for (std::size_t leaf = 0; leaf < 2; ++leaf)
            opening.gates[i].leaves[leaf] = ScenePath::load(level_.carp(), kDescentGates[i].paths[leaf]);
    for (std::size_t i = 0; i < opening.wreck_paths.size(); ++i)
        opening.wreck_paths[i] = ScenePath::load(level_.carp(), kDescentWreckParts[i].path);
    opening.silo_entry = ScenePath::load(level_.carp(), "path_Camera01SEQ1");
    opening.chase_sub = ScenePath::load(level_.carp(), "path_STDMiniSubChase");
    opening.dock_entry = ScenePath::load(level_.carp(), "path_Camera01SEQ2");
    if (const auto route = std::ranges::find(data_.vehicle_paths, kBeachHandoff, &VehiclePathStart::element);
        route != data_.vehicle_paths.end() &&
        std::ranges::find(data_.success_events, kDescentSuccess) != data_.success_events.end()) {
        const std::string_view name = data_.spawns[route->spawn].path;
        if (name.starts_with("rspath_")) opening.extraction_path = ScenePath::load(level_.carp(), name.substr(2));
    }
    if (const auto rule = std::ranges::find(data_.rules, kAttackSubController, &MissionRule::element);
        rule != data_.rules.end() && rule->type == 9) {
        const float delay = std::bit_cast<float>(rule->parameters[2]);
        if (std::isfinite(delay) && delay > 0.0f) opening.attack_sub_delay = delay;
    }
    if (const auto placement = std::ranges::find(data_.player_placements, kDockHandoff, &PlayerPlacement::element);
        placement != data_.player_placements.end())
        opening.dock_spawn = placement->spawn;
    constexpr std::string_view mine_paths[] = {"path_mine45L", "path_mine45R", "path_mineV", "path_mineH"};
    for (std::size_t i = 0; i < std::size(mine_paths); ++i) {
        try {
            opening.paths[i] = ScenePath::load(level_.carp(), mine_paths[i]);
        } catch (const FormatError&) {
            // A missing motion track still leaves the mine at its authored spawn.
        }
    }
    // The stacked AIEl helimines are spawn templates; positioned mines use
    // the AISp anchors together with their short, repeated movement paths.
    for (const AiSpawnPoint& spot : data_.spawns) {
        if (!std::string_view(spot.path).starts_with("rspath_mine")) continue;
        const auto path = std::ranges::find(mine_paths, std::string_view(spot.path).substr(2));
        if (path == std::end(mine_paths)) continue;
        opening.mine_routes.push_back({spot.pos, std::size_t(path - std::begin(mine_paths))});
        opening.mines.push_back({spot.pos, spot.yaw});
    }
    if (checkpoint == DrivingCheckpoint::DescentMineExit || checkpoint == DrivingCheckpoint::DescentChase ||
        checkpoint == DrivingCheckpoint::DescentDocks) {
        opening.warned = opening.advice_played = opening.remote_advice_played = true;
        opening.grids.fill(DescentOpening::Grid::Disabled);
    }
    if (checkpoint == DrivingCheckpoint::DescentDocks && opening.dock_spawn) {
        const auto& spawn = data_.spawns[*opening.dock_spawn];
        session_.place_at_start(spawn.pos, spawn.yaw);
        opening.stage = DescentOpening::Stage::Docks;
        std::fill_n(opening.charges.begin(), kDescentSiloChargeCount, true);
        apply_actor_activations(kDockPlayerTrigger);
        opening.dock_patrols_awake = true;
        objective_ = "Reach the docks";
    } else if (checkpoint == DrivingCheckpoint::DescentChase) {
        std::fill_n(opening.charges.begin(), kDescentSiloChargeCount, true);
        begin_descent_chase();
    } else if (checkpoint == DrivingCheckpoint::DescentMineExit) {
        // Start after the upstream EL35 approach volume, headed toward the silo.
        opening.stage = DescentOpening::Stage::Minefield;
        objective_ = kAlternateWay;
        session_.place_at_start({1431.0f, -324.88f, 1385.8f}, 1.7802f);
        move_descent_gate(0, 60.0f);
    }
}

void Mission::descent_radio(std::string_view cue, std::string_view subtitle, float duration) {
    sfx_.push_back({std::string(cue), session_.player_position(), 1.0f, true});
    hud_.radio_subtitle = subtitle;
    hud_.radio_timer = duration;
}

bool Mission::tick_descent_scene(const PadState& pad) {
    if (!descent_) return false;
    auto& opening = *descent_;
    using Stage = DescentOpening::Stage;
    if (descent_camera_ && opening.stage != Stage::PatrolPass) {
        ++opening.scene_ticks;
        hud_.radio_timer = std::max(0.0f, hud_.radio_timer - kDt);
        tick_descent_gates();
        if (opening.stage == Stage::SiloIntro) {
            const auto& path = opening.silo_entry;
            const float frame = std::min(path.end_frame(), path.end_frame() * float(opening.scene_ticks) / 480.0f);
            descent_camera_ = scene_camera(path, frame);
            if (opening.scene_ticks == 240)
                sfx_.push_back({"iap_r_m_9.asf", session_.player_position(), 1.0f, true});
            if (opening.scene_ticks < 480) return true;
            session_.place_at_start({1459.362f, -324.876f, 1380.136f}, 2.02458f);
            opening.stage = Stage::Silo;
            objective_ = "Plant charges on missiles";
        } else if (opening.stage == Stage::SiloEscape) {
            if (opening.scene_ticks == 60) {
                move_descent_gate(1, 30.0f);
                apply_actor_activations(kSiloExitOpens);
            }
            if (opening.scene_ticks < 360) return true;
        } else if (opening.stage == Stage::ChaseIntro) {
            tick_descent_chase_sub(session_.player_position());
            if (opening.scene_ticks < 240) return true;
            opening.stage = Stage::Chase;
            objective_ = "Follow sub into base";
        } else if (opening.stage == Stage::DockIntro) {
            tick_descent_chase_sub(session_.player_position());
            if (opening.scene_ticks >= 180) tick_descent_dock_patrols();
            const float frame = 0.5f * float(opening.scene_ticks);
            descent_camera_ = scene_camera(opening.dock_entry, frame);
            if (frame < opening.dock_entry.end_frame()) return true;
            const auto& spawn = data_.spawns[*opening.dock_spawn];
            session_.place_at_start(spawn.pos, spawn.yaw);
            opening.stage = Stage::Docks;
            objective_ = "Reach the docks";
        } else if (opening.stage == Stage::Extraction) {
            const auto& path = *opening.extraction_path;
            const Mat4 previous = path.pose(opening.extraction_frame);
            opening.extraction_frame += 0.5f * opening.extraction_rate;
            const float frame = opening.extraction_frame;
            const Mat4 pose = path.pose(frame);
            const Vec3 position{pose[12], pose[13], pose[14]};
            const Vec3 from{previous[12], previous[13], previous[14]};
            const Vec3 travel = position - from;
            if (length(travel) > 0.001f)
                session_.place_at_start(position, std::atan2(travel[0], travel[2]));
            if (const auto* cut = element_at(data_, kExtractionCameraCut);
                opening.extraction_rate == 1.0f && cut && intersects_trigger(*cut, from, position)) {
                descent_camera_ = descent_camera(level_.carp(), 2);
                opening.extraction_rate = 0.6f;  // EL92 applies this playback multiplier with the camera cut.
            }
            const auto* arrival = element_at(data_, kExtractionArrival);
            if (frame < path.end_frame()) {
                if (!arrival) return true;
                Trigger hull_contact = *arrival;
                hull_contact.half[0] += 0.5f;
                if (!crosses_slab(&hull_contact, from, position, true) &&
                    !crosses_slab(&hull_contact, from, position, false)) return true;
            }
            state_ = MissionState::Won;
            banner_ = "MISSION COMPLETE";
            hud_.banner = banner_;
            hud_.won = true;
            descent_camera_.reset();
            return true;
        }
        descent_camera_.reset();
        hud_.objective = objective_;
        hud_.objective_timer = 4.0f;
        fire_pad_.push(pad);
        return false;
    }
    if (opening.stage != Stage::PatrolPass) return false;
    const int t = ++opening.patrol_tick;
    hud_.radio_timer = std::max(0.0f, hud_.radio_timer - kDt);
    const auto patrol = std::ranges::find(ai_, kPatrolSub, &AiCar::roster_slot);
    if (patrol != ai_.end()) {
        const Vec3 pos = kPatrolStart + kPatrolVelocity * (float(t) * kDt);
        patrol->driver->reset(pos, kPatrolYaw, session_.collision());
    }
    if (t == 165)
        descent_radio("iap_r_alu_7.asf", "We've got company James. We should get out of the main channel.", 3.2f);
    if (t < 300) return true;

    opening.stage = DescentOpening::Stage::Wreck;
    opening.wreck_started = clock_;
    descent_camera_.reset();
    if (patrol != ai_.end()) {
        patrol->driver->set_role(AiRole::Traffic);
    }
    objective_ = kAlternateWay;
    hud_.objective = objective_;
    hud_.objective_timer = 4.0f;
    fire_pad_.push(pad);
    return false;
}

void Mission::tick_descent_opening(const Vec3& previous) {
    if (!descent_) return;
    auto& opening = *descent_;
    const Vec3 pos = session_.player_position();
    tick_descent_gates();
    hud_.objective_timer = std::max(0.0f, hud_.objective_timer - kDt);
    hud_.radio_timer = std::max(0.0f, hud_.radio_timer - kDt);
    if (ticks_ == 0 && opening.stage == DescentOpening::Stage::Shelf)
        descent_radio("iap_r_m_10.asf",
            "007 - you need to infiltrate Drake's island undetected.\nLook for an entry point and stay clear of patrols.", 8.0f);

    bool illuminated = false;
    for (std::size_t i = 0; i < opening.lights.size(); ++i) {
        const auto& source = kLights[i];
        const float sweep = std::sin(clock_ * 6.2831853f / source.period + float(i) * 2.1f);
        const Vec3 axis = source.aim + Vec3{sweep * source.sweep, 0, sweep * source.sweep * 0.36f} - source.origin;
        const float length_to_aim = length(axis);
        const Vec3 direction = axis * (1.0f / length_to_aim);
        SegmentHit hit;
        const Vec3 start = source.origin + direction * 2.0f;
        const Vec3 end = source.origin + direction * (length_to_aim + 8.0f);
        const float reach = session_.collision().segment_hit(start, end, hit) ? length(hit.point - source.origin)
                                                                          : length_to_aim + 8.0f;
        opening.lights[i] = {source.origin, direction, reach, source.radius * reach / length_to_aim};
        if (opening.stage != DescentOpening::Stage::Wreck || opening.detected) continue;
        const Vec3 offset = pos - source.origin;
        const float along = dot(offset, direction);
        const float radius = source.radius * along / length_to_aim;
        if (along <= 0 || along >= reach || length(offset - direction * along) > radius) continue;
        if (!session_.collision().segment_hit(start, pos, hit) || hit.t >= 0.985f) illuminated = true;
    }

    const Vec3 hull = session_.player_forward() * 2.4f;
    const auto* mine_exit = element_at(data_, kDescentGates[0].trigger);
    if (crosses_slab(mine_exit, previous + hull, pos + hull, true))
        move_descent_gate(0, 60.0f);
    const bool main_pass = crosses_slab(element_at(data_, 31), previous + hull, pos + hull, true);
    const bool side_pass = crosses_slab(element_at(data_, 211), previous + hull, pos + hull, true);
    if (opening.stage == DescentOpening::Stage::Shelf && (main_pass || side_pass)) {
        opening.stage = DescentOpening::Stage::PatrolPass;
        opening.patrol_tick = 0;
        // The stock scene hands control back at the authored el212 placement.
        if (const auto* restart = element_at(data_, main_pass ? 212 : 213))
            session_.place_at_start(restart->pos, std::atan2(restart->forward[0], restart->forward[2]));
        if (const auto patrol = std::ranges::find(ai_, kPatrolSub, &AiCar::roster_slot); patrol != ai_.end()) {
            patrol->active = true;
            patrol->driver->reset(kPatrolStart, kPatrolYaw, session_.collision());
        }
        descent_camera_ = descent_camera(level_.carp(), 0);
        return;
    }

    if (opening.stage == DescentOpening::Stage::Wreck && !opening.sentry_launched) {
        const auto* wreck = element_at(data_, 172);
        const auto* lower_pass = element_at(data_, 210);
        if (crosses_slab(wreck, previous + hull, pos + hull, true) ||
            crosses_slab(lower_pass, previous + hull, pos + hull, true)) {
            opening.sentry_launched = true;
            if (const auto sentry = std::ranges::find(ai_, kSentrySub, &AiCar::roster_slot); sentry != ai_.end()) {
                sentry->active = true;
                sentry->driver->set_role(AiRole::Traffic);
            }
        }
    }
    if (!opening.warned && opening.stage != DescentOpening::Stage::Minefield &&
        crosses_slab(element_at(data_, 161), previous + hull, pos + hull, false)) {
        opening.warned = true;
        descent_radio("iap_r_q_16.asf", "Wrong way 007!  Do pay attention.", 3.2f);
    }

    tick_wreck_patrol(illuminated);

    if (opening.grid_alarm_until > 0 && clock_ >= opening.grid_alarm_until) {
        state_ = MissionState::Lost;
        banner_ = "MISSION FAILED - sensor grid tripped";
        hud_.banner = banner_;
        hud_.lost = true;
        return;
    }
    for (std::size_t i = 0; i < kDescentSensorGrids.size(); ++i) {
        if (!descent_grid_online(i) || opening.grid_alarm_until > 0) continue;
        const auto* sensor = element_at(data_, kDescentSensorGrids[i].crossing);
        if (crosses_slab(sensor, previous + hull, pos + hull, true) ||
            crosses_slab(sensor, previous + hull, pos + hull, false)) {
            opening.grids[i] = DescentOpening::Grid::Tripped;
            opening.grid_alarm_until = clock_ + 4.0f;
            sfx_.push_back({"SFX_alarm", pos, 1.0f});
            sfx_.push_back({"iap_r_q_10.asf", pos, 1.0f, true});
        }
    }

    if (!opening.remote_advice_played) {
        const auto* a = element_at(data_, 132);
        const auto* b = element_at(data_, 133);
        if ((a && crosses(previous, pos, a->pos, a->radius)) ||
            (b && crosses(previous, pos, b->pos, b->radius))) {
            opening.remote_advice_played = true;
            descent_radio("iap_r_q_33.asf", "Your remote torpedoes aren't as powerful, 007,\nbut they'll allow you to eliminate hard-to-reach targets.", 6.0f);
        }
    }
    if (!opening.advice_played && descent_grid_online(0)) {
        const auto* first = element_at(data_, 76);
        const auto* second = element_at(data_, 134);
        if ((first && crosses(previous, pos, first->pos, first->radius)) ||
            (second && crosses(previous, pos, second->pos, second->radius))) {
            opening.advice_played = true;
            opening.stage = DescentOpening::Stage::Minefield;
            descent_radio("iap_r_q_12.asf", kAvoidSensors, 6.0f);
        }
    }

    tick_descent_silo(previous, pos);
    if (opening.stage == DescentOpening::Stage::Chase) {
        const auto lead = std::ranges::find(ai_, kChaseSub, &AiCar::roster_slot);
        if (lead != ai_.end() && lead->active && !lead->live()) {
            state_ = MissionState::Lost;
            banner_ = "MISSION FAILED - lead submarine destroyed";
            return;
        }
        tick_descent_chase_sub(previous);
        if (const auto* trigger = element_at(data_, kDockHandoff);
            opening.dock_spawn && trigger && intersects_trigger(*trigger, previous, pos)) {
            opening.stage = DescentOpening::Stage::DockIntro;
            opening.scene_ticks = 0;
            descent_camera_ = scene_camera(opening.dock_entry, 0.0f);
        }
    }
    if (opening.stage == DescentOpening::Stage::Docks) tick_descent_docks(previous);

    for (std::size_t i = 0; i < opening.mines.size(); ++i) {
        auto& mine = opening.mines[i];
        if (!mine.active || length(pos - opening.mine_routes[i].origin) > 210.0f) continue;
        const auto& route = opening.mine_routes[i];
        const auto& path = opening.paths[route.path];
        if (!path.positions.empty() && path.end_frame() > 0) {
            const Mat4 pose = path.pose(std::fmod(clock_ * 30.0f + float(i) * 17.0f, path.end_frame()));
            const Vec3 delta = Vec3{pose[12], pose[13], pose[14]} - path.positions.front().value;
            const float angle = mine.yaw + 0.7853982f;
            const float s = std::sin(angle), c = std::cos(angle);
            mine.position = route.origin + Vec3{c * delta[0] + s * delta[2], delta[1], -s * delta[0] + c * delta[2]};
        }
        if (crosses(previous, pos, mine.position, 3.0f)) {
            mine.active = false;
            damage_player(65, 0, "Sea mine");
            sfx_.push_back({"SFX_ExplosionTrans", mine.position, 1.0f});
        }
    }
}

void Mission::tick_wreck_patrol(bool illuminated) {
    auto& opening = *descent_;
    if (opening.stage != DescentOpening::Stage::Wreck) return;
    const Vec3 pos = session_.player_position();
    const auto& collision = session_.collision();
    const auto alpha = std::ranges::find(ai_, kPatrolSub, &AiCar::roster_slot);
    const auto sentry = std::ranges::find(ai_, kSentrySub, &AiCar::roster_slot);
    const auto can_see = [&](const AiCar& actor, float range) {
        SegmentHit hit;
        const Vec3 eye = actor.driver->position();
        return length(pos - eye) < range && !collision.segment_hit(eye, pos, hit);
    };
    const auto fire = [&](AiCar& actor, float& fire_at, float bow) {
        auto& weapons = actor.driver->weapons();
        weapons.update(kDt);
        if (clock_ < fire_at) return;
        const Vec3 p = actor.driver->position(), delta = pos - p;
        const float distance = length(delta);
        if (distance < bow + 4.0f || !can_see(actor, 135.0f)) return;
        const Vec3 direction = delta * (1.0f / distance);
        const Vec3 muzzle = p + direction * bow;
        weapons.fire_secondary(clock_, muzzle, direction, false, projectiles_, sfx_);
        fire_at = clock_ + 4.0f;
    };

    if (alpha != ai_.end() && alpha->live()) {
        // Use the authored AICo #23 and #41 open-water positions, with
        // seabed clearance for Alpha's 38-metre hull.
        const Vec3 course = opening.detected ? Vec3{272.361f, 16.5f, 287.951f}
                                            : Vec3{379.503f, 11.0f, 534.483f};
        const Vec3 half = alpha->model >= 0 ? models_[std::size_t(alpha->model)].half : Vec3{};
        swim_leg(*alpha, course, opening.detected ? 17.0f : 9.0f, collision, half);
        if (!opening.sentry_launched && opening.detected) fire(*alpha, opening.alpha_fire_at, 19.5f);
    }
    const bool outer_water = !opening.sentry_launched;
    opening.light_exposure = illuminated && outer_water ? opening.light_exposure + kDt
        : std::max(0.0f, opening.light_exposure - 3.0f * kDt);
    const bool exposed_to_pass = outer_water && clock_ >= opening.wreck_started + 11.8f && pos[1] > 0.0f;
    if (!opening.detected && (opening.light_exposure >= 0.42f || exposed_to_pass)) {
        opening.detected = true;
        opening.alpha_fire_at = clock_ + 4.0f;
        if (alpha != ai_.end()) alpha->driver->set_role(AiRole::Pursuer);
        message("You've been spotted!", 3.5f);
        sfx_.push_back({"SFX_alarm", pos, 1.0f});
        sfx_.push_back({"iap_chasestart.asf", pos, 1.0f, true});
        descent_radio("iap_r_q_21.asf", "I believe this mission called for stealth, 007.", 3.5f);
    }

    if (!opening.sentry_launched || sentry == ai_.end() || !sentry->live()) return;
    constexpr std::size_t nodes[] = {7, 8, 10, 17};
    // AICo #62 lies against the cave floor in the extracted collision.
    // Use its RN approach node for the wait before continuing toward #61.
    const auto* handoff = element_at(data_, 98);
    if (handoff && length(pos - handoff->pos) < 32.0f) opening.sentry_continue = true;
    const std::size_t limit = opening.sentry_continue ? std::size(nodes) : 3;
    if (opening.sentry_node < limit && data_.route.size() > nodes[opening.sentry_node]) {
        if (swim_leg(*sentry, data_.route[nodes[opening.sentry_node]], 11.0f, collision)) ++opening.sentry_node;
    } else if (opening.sentry_continue && opening.sentry_node == std::size(nodes)) {
        if (swim_leg(*sentry, {728.52f, -7.63f, 496.61f}, 8.0f, collision)) ++opening.sentry_node;
    }

    if (opening.sentry_alert) fire(*sentry, opening.sentry_fire_at, 3.0f);
}

void Mission::detect_wreck_torpedo(const Vec3& from, const Vec3& to) {
    auto& opening = *descent_;
    if (opening.stage != DescentOpening::Stage::Wreck || !opening.sentry_launched || opening.sentry_alert) return;
    // These volumes filter on the projectile body class in DRIVING.ELF.
    // The Aston crossing the same volume leaves the sentry on patrol.
    for (const int element : {69, 115, 116, 122, 123, 124, 125, 126}) {
        const auto* trigger = element_at(data_, element);
        if (!trigger || !intersects_trigger(*trigger, from, to)) continue;
        opening.sentry_alert = true;
        opening.sentry_fire_at = clock_ + 4.0f;
        message("Weapons fire alerted the sentry", 3.5f);
        sfx_.push_back({"iap_r_q_10.asf", from, 1.0f, true});
        break;
    }
}

void Mission::tick_descent_chase_sub(const Vec3& previous_player) {
    const auto mini = std::ranges::find(ai_, kChaseSub, &AiCar::roster_slot);
    if (mini == ai_.end() || !mini->live()) return;
    auto& opening = *descent_;
    const auto& path = opening.chase_sub;
    const auto position_at = [&](float frame) -> Vec3 {
        if (frame < 0.0f) {
            const Vec3 launch = opening.chase_launch;
            return launch + (path.positions.front().value - launch) * ((frame + 45.0f) / 45.0f);
        }
        const auto pose = path.pose(frame);
        return {pose[12], pose[13], pose[14]};
    };
    const Vec3 p = position_at(opening.chase_frame);
    const Vec3 previous_sub = mini->driver->position();
    const Vec3 player = session_.player_position();
    if (!opening.dock_patrols_awake) {
        const auto* lead_trigger = element_at(data_, kDockLeadTrigger);
        const auto* player_trigger = element_at(data_, kDockPlayerTrigger);
        if (lead_trigger && intersects_trigger(*lead_trigger, previous_sub, p)) {
            apply_actor_activations(lead_trigger->element);
            opening.dock_patrols_awake = true;
        } else if (player_trigger && intersects_trigger(*player_trigger, previous_player, player)) {
            apply_actor_activations(player_trigger->element);
            opening.dock_patrols_awake = true;
        }
    }
    if (opening.wreck_frame >= 0.0f) {
        opening.wreck_frame += 0.5f;
    } else if (const auto* trigger = element_at(data_, kWreckBreaksApart);
               trigger && (intersects_trigger(*trigger, previous_sub, p) ||
                           intersects_trigger(*trigger, previous_player, player))) {
        opening.wreck_frame = 0.0f;
        for (const auto& part : kDescentWreckParts)
            session_.set_track_instance_enabled(part.instance, false);
    }
    SegmentHit obstruction;
    const bool blocked = session_.collision().segment_hit(previous_sub, p, obstruction);
    for (std::size_t i = 0; i < kDescentGates.size(); ++i) {
        const auto& definition = kDescentGates[i];
        if (definition.exit_trigger < 0) continue;
        auto& gate = opening.gates[i];
        if (!gate.opened_for_lead) {
            const auto* trigger = element_at(data_, definition.trigger);
            // The authored radius also catches the lead hull on the approach
            // to the final airlock, where its origin misses the thin volume.
            if (trigger && (intersects_trigger(*trigger, previous_sub, p) ||
                            intersects_trigger(*trigger, previous_player, player) ||
                            (i == kDescentGates.size() - 1 &&
                             crosses(previous_sub, p, trigger->pos, trigger->radius)))) {
                gate.opened_for_lead = true;
                move_descent_gate(i, 30.0f);
            }
        } else {
            const auto* exit = element_at(data_, definition.exit_trigger);
            if (!exit) continue;
            const bool both_through = gate.lead_through && gate.player_through;
            gate.lead_through |= intersects_trigger(*exit, previous_sub, p);
            gate.player_through |= intersects_trigger(*exit, previous_player, player);
            if (gate.lead_through && gate.player_through && !both_through)
                move_descent_gate(i, -30.0f);
        }
        if (blocked && gate.rate > 0.0f) {
            const Vec3 center = (gate.leaves[0].positions.front().value + gate.leaves[1].positions.front().value) * 0.5f;
            if (length(obstruction.point - center) < 8.0f) return;
        }
    }
    const float before = std::max(-45.0f, opening.chase_frame - 1.0f);
    const Vec3 direction = position_at(opening.chase_frame + 1.0f) - position_at(before);
    if (length(direction) > 0.01f) {
        const Vec3 forward = direction * (1.0f / length(direction));
        const Vec3 lateral = cross(Vec3{0, 1, 0}, forward);
        const float lateral_length = length(lateral);
        const Vec3 right = lateral_length > 1e-4f ? lateral * (1.0f / lateral_length) : Vec3{1, 0, 0};
        const Vec3 up = cross(forward, right);
        opening.chase_sub_matrix = Mat4{right[0], right[1], right[2], 0,
                                        up[0], up[1], up[2], 0,
                                        forward[0], forward[1], forward[2], 0, p[0], p[1], p[2], 1};
        mini->driver->reset(p, std::atan2(forward[0], forward[2]), session_.collision());
    }
    opening.chase_frame = std::min(path.end_frame(), opening.chase_frame + 0.5f);
}

void Mission::tick_descent_silo(const Vec3& previous, const Vec3& pos) {
    using Stage = DescentOpening::Stage;
    auto& opening = *descent_;
    if (opening.stage == Stage::Minefield) {
        const auto* entrance = element_at(data_, 149);
        const Vec3 bow = session_.player_forward() * 2.4f;
        if (!crosses_slab(entrance, previous + bow, pos + bow, false)) return;
        opening.stage = Stage::SiloIntro;
        opening.scene_ticks = 0;
        move_descent_gate(0, 60.0f);
        descent_camera_ = session_.camera_pose();
        descent_radio("iap_r_bond_7.asf",
            "M - our worst fears are confirmed. Drake's been stockpiling nuclear missiles, not disarming them.", 7.0f);
        for (AiCar& a : ai_) if (a.roster_slot == 7 || a.roster_slot == 8) a.active = true;
    } else if (opening.stage == Stage::Silo) {
        hud_.q_charge_ready = false;
        std::size_t nearest = kDescentSiloChargeCount;
        float distance = 9.0f;
        for (std::size_t i = 0; i < kDescentSiloChargeCount; ++i) {
            if (opening.charges[i]) continue;
            const auto* target = element_at(data_, 151 + int(i));
            if (!target) continue;
            const float candidate = length(pos - target->pos);
            if (candidate < distance) distance = candidate, nearest = i;
        }
        if (nearest == kDescentSiloChargeCount) return;
        hud_.q_charge_ready = true;
        if (!fire_pad_.pressed(kPadL1) || descent_torpedo_camera()) return;
        opening.charges[nearest] = true;
        hud_.q_charge_ready = false;
        sfx_.push_back({"SFX_iap_trackerAttach", pos, 1.0f});
        const int placed = std::ranges::count(std::span(opening.charges).first<kDescentSiloChargeCount>(), true);
        message("Q-Charges planted: " + std::to_string(placed) + "/6", 2.5f);
        if (placed != int(kDescentSiloChargeCount)) return;
        opening.escape_start = clock_;
        opening.stage = Stage::SiloEscape;
        objective_ = "Leave the missile chamber";
        hud_.objective_timer = 4.0f;
        descent_radio("iap_r_m_6.asf", "Right 007, now get out of there!", 3.0f);
    } else if (opening.stage == Stage::SiloEscape) {
        if (opening.gates[1].frame == 0 && clock_ >= opening.escape_start + 2.0f) {
            opening.scene_ticks = 0;
            descent_camera_ = descent_camera(level_.carp(), 8);
            return;
        }
        const auto* chase = element_at(data_, kDescentGates[1].trigger);
        if (!crosses_slab(chase, previous, pos, false)) return;
        begin_descent_chase();
    }
}

void Mission::begin_descent_chase() {
    auto& opening = *descent_;
    opening.stage = DescentOpening::Stage::ChaseIntro;
    opening.scene_ticks = 0;
    descent_camera_ = descent_camera(level_.carp(), 1);
    if (const auto* handoff = element_at(data_, 214))
        session_.place_at_start(handoff->pos, std::atan2(handoff->forward[0], handoff->forward[2]));
    move_descent_gate(1, -30.0f);
    descent_radio("iap_r_alu_33.asf", "We should follow that sub, James - it might be our only way into the base!", 4.0f);
    sfx_.push_back({"iap_chasestart.asf", session_.player_position(), 1.0f, true});
    opening.chase_frame = -45.0f;
    if (const auto mini = std::ranges::find(ai_, kChaseSub, &AiCar::roster_slot); mini != ai_.end()) {
        opening.chase_launch = mini->driver->position();
        mini->driver->set_role(AiRole::Traffic);
    }
    apply_actor_activations(kDescentGates[1].trigger);
    tick_descent_chase_sub(session_.player_position());
}

void Mission::tick_descent_dock_patrols() {
    if (!descent_->dock_patrols_awake) return;
    // Each actor has its own approach volume. The later AICo changes refer to
    // a shared docking area, so retain the per-actor approaches here.
    for (const ActorControllerChange& change : data_.actor_controllers) {
        if (change.element != kDockPatrolController || change.roster_slot < 4 || change.roster_slot > 6) continue;
        const auto actor = std::ranges::find(ai_, change.roster_slot, &AiCar::roster_slot);
        const auto* approach = element_at(data_, 223 + (change.roster_slot - 4));
        if (actor == ai_.end() || !actor->live() || !approach) continue;
        // The volumes extend below the swim lanes. Keep the starting trim at
        // hull depth while the actor approaches its assigned corridor.
        Vec3 target = approach->pos;
        target[1] = change.target[1];
        actor->driver->set_role(AiRole::Traffic);
        swim_leg(*actor, target, 7.0f, session_.collision());
    }
}

void Mission::tick_descent_docks(const Vec3& previous_player) {
    auto& opening = *descent_;
    const Vec3 player = session_.player_position();
    tick_descent_dock_patrols();
    if (!opening.dock_charges_ready) {
        const auto* briefing = element_at(data_, kDockChargeBriefing);
        if (!briefing || !intersects_trigger(*briefing, previous_player, player)) return;
        opening.dock_charges_ready = true;
        const auto control = std::ranges::find(data_.actor_controllers, kAttackSubController,
                                                &ActorControllerChange::element);
        if (control != data_.actor_controllers.end()) {
            opening.attack_sub_slot = control->roster_slot;
            opening.attack_sub_start = clock_;
            apply_actor_activations(kDockChargeBriefing);
            const auto attack = std::ranges::find(ai_, control->roster_slot, &AiCar::roster_slot);
            if (attack != ai_.end() && attack->live()) {
                const Vec3 start = attack->driver->position();
                const Vec3 along = control->target - start;
                attack->driver->reset(start, std::atan2(along[0], along[2]), session_.collision());
            }
        }
        objective_ = "Place Q-Charges on docked submarines";
        hud_.objective_timer = 4.0f;
        descent_radio("iap_r_m_14.asf",
                      "We can't allow Drake to control nuclear subs. You must find a way to destroy them.", 5.0f);
    }
    tick_descent_attack_sub();

    hud_.q_charge_ready = false;
    hud_.dock_charge_target.reset();
    const auto dock_charges = std::span(opening.charges).subspan(kDescentSiloChargeCount);
    hud_.dock_charges_planted = std::ranges::count(dock_charges, true);
    if (const auto* beach = element_at(data_, kBeachHandoff);
        beach && (crosses_slab(beach, previous_player, player, true) || crosses_slab(beach, previous_player, player, false))) {
        const auto attack = std::ranges::find(ai_, opening.attack_sub_slot, &AiCar::roster_slot);
        if (hud_.dock_charges_planted < int(dock_charges.size())) {
            const int remaining = int(dock_charges.size()) - hud_.dock_charges_planted;
            message(remaining == 1 ? "One docked submarine still needs a Q-Charge"
                                   : std::to_string(remaining) + " docked submarines still need Q-Charges", 4.0f);
        } else if (attack != ai_.end() && attack->active && !attack->live() && opening.extraction_path) {
            opening.stage = DescentOpening::Stage::Extraction;
            opening.scene_ticks = 0;
            descent_camera_ = descent_camera(level_.carp(), 11);
            return;
        } else if (attack != ai_.end() && attack->live()) {
            message("Destroy the attack submarine before extraction", 4.0f);
        }
    }
    std::optional<std::size_t> nearest;
    float best = 0.0f;
    float nearest_missing = 0.0f;
    const Vec3 bow = player + session_.player_forward() * 2.4f;
    for (std::size_t i = 0; i < std::size(kDockChargeInteractions); ++i) {
        const std::size_t charge = kDescentSiloChargeCount + i;
        if (opening.charges[charge]) continue;
        const auto event = std::ranges::find(data_.vehicle_interactions, kDockChargeInteractions[i],
                                             &VehicleInteraction::element);
        if (event == data_.vehicle_interactions.end() || event->type != 0x14) continue;
        const Vec3 target = data_.triggers[event->anchor].pos;
        const float distance = length(player - target);
        if (!hud_.dock_charge_target || distance < nearest_missing) {
            hud_.dock_charge_target = target;
            nearest_missing = distance;
        }
        if (nearest && distance >= best) continue;
        const auto can_reach = [&](const Vec3& from, float reach) {
            if (reach > event->range) return false;
            SegmentHit wall;
            return !session_.collision().segment_hit(from, target, wall) || wall.t * reach >= reach - 1.0f;
        };
        if (!can_reach(player, distance) && !can_reach(bow, length(bow - target))) continue;
        nearest = charge;
        best = distance;
    }
    if (!nearest || descent_torpedo_camera()) return;
    hud_.q_charge_ready = true;
    if (!fire_pad_.pressed(kPadL1)) return;
    opening.charges[*nearest] = true;
    hud_.q_charge_ready = false;
    sfx_.push_back({"SFX_iap_trackerAttach", player, 1.0f});
    const int placed = ++hud_.dock_charges_planted;
    hud_.dock_charge_target.reset();
    message("Q-Charges planted: " + std::to_string(placed) + "/" + std::to_string(dock_charges.size()), 2.5f);
    if (placed == int(dock_charges.size())) {
        const auto attack = std::ranges::find(ai_, opening.attack_sub_slot, &AiCar::roster_slot);
        objective_ = attack != ai_.end() && attack->live() ? "Destroy enemy attack sub" : "Reach the beach";
        hud_.objective_timer = 4.0f;
    }
}

void Mission::tick_descent_attack_sub() {
    auto& opening = *descent_;
    if (opening.attack_sub_slot < 0) return;
    const auto attack = std::ranges::find(ai_, opening.attack_sub_slot, &AiCar::roster_slot);
    if (attack == ai_.end() || !attack->live()) {
        if (objective_ == "Destroy enemy attack sub") {
            objective_ = "Reach the beach";
            hud_.objective_timer = 4.0f;
        }
        return;
    }
    if (clock_ < opening.attack_sub_start + opening.attack_sub_delay) return;
    const auto control = std::ranges::find(data_.actor_controllers, kAttackSubController,
                                          &ActorControllerChange::element);
    if (control == data_.actor_controllers.end()) return;
    swim_leg(*attack, control->target, 5.0f, session_.collision(), {3, 2.5f, 18});
    const Vec3 position = attack->driver->position();
    const Vec3 player = session_.player_position();
    const Vec3 delta = player - position;
    const float distance = length(delta);
    auto& weapons = attack->driver->weapons();
    weapons.update(kDt);
    if (distance <= 22.0f || distance >= 135.0f) return;
    const Vec3 direction = delta * (1.0f / distance);
    const Vec3 muzzle = position + direction * 18.0f;
    SegmentHit hit;
    if (session_.collision().segment_hit(position, player, hit)) return;
    if (!opening.attack_sub_announced) {
        opening.attack_sub_announced = true;
        opening.attack_sub_fire_at = clock_ + 3.0f;
        descent_radio("iap_r_alu_20.asf", "James, that sub is blocking our access to the beach!", 5.0f);
        sfx_.push_back({"iap_chasestart.asf", position, 1.0f, true});
    }
    if (clock_ >= opening.attack_sub_fire_at &&
        weapons.fire_secondary(clock_, muzzle, direction, false, projectiles_, sfx_))
        opening.attack_sub_fire_at = clock_ + 4.0f;
}

bool Mission::hit_descent_mine(const Vec3& from, const Vec3& to) {
    if (!descent_) return false;
    for (auto& mine : descent_->mines) {
        if (!mine.active || !crosses(from, to, mine.position, 2.0f)) continue;
        mine.active = false;
        return true;
    }
    return false;
}

bool Mission::hit_descent_grid(const Vec3& from, const Vec3& to) {
    if (!descent_) return false;
    for (std::size_t i = 0; i < kDescentSensorGrids.size(); ++i) {
        if (!descent_grid_online(i)) continue;
        const auto* fuse = element_at(data_, kDescentSensorGrids[i].power_hit);
        if (!fuse || !crosses(from, to, fuse->pos, 2.7f)) continue;
        descent_->grids[i] = DescentOpening::Grid::Disabled;
        const auto* grid = element_at(data_, kDescentSensorGrids[i].crossing);
        sfx_.push_back({"SFX_iap_pwrgridexp", grid ? grid->pos : fuse->pos, 1.0f});
        message("Sensor grid disabled", 3.0f);
        return true;
    }
    return false;
}

}  // namespace nf::driving
