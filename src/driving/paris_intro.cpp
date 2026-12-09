#include "driving/paris_intro.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "driving/paris_audio.hpp"
#include "driving/track_collision.hpp"
#include "driving/vehicle_params.hpp"

namespace nf::driving {
namespace {

constexpr int kFleeingCar = ParisIntro::kFleeingCarSlot;
constexpr int kFollowingCar = 3;
constexpr int kOpeningBombVan = 10;
constexpr int kGunmanCar = 5;
constexpr int kCanalPursuer = 13;
constexpr int kCrashCourier = 14;
constexpr int kDominiqueStreet = 23;
constexpr int kDominiqueConstruction = 8;
constexpr int kFirstConstructionPursuer = 6;
constexpr int kSecondConstructionPursuer = 7;
constexpr int kChainElement = 712;
constexpr int kHandoffElement = 688;
constexpr int kRetryDialogueElement = 717;
constexpr std::size_t kOpeningCrashCameraOffset = 128;  // el713 links Cams::128.
constexpr std::size_t kChainFailCameraOffset = 384;  // el721 links Cams::384.
constexpr std::size_t kStreetRejoinCameraOffset = 576;  // el750 links Cams::576.
constexpr float kWheelReaction = 2.8f;
constexpr float kWheelWindow = 14.0f;
constexpr float kOpeningCrash = 2.2f;
constexpr float kOpeningFlightStart = 19.0f;
constexpr float kOpeningFlightEnd = 215.0f;
constexpr float kOpeningFlightRate = 22.5f;
constexpr float kOpeningRoadEnd = (kOpeningFlightEnd - kOpeningFlightStart) / kOpeningFlightRate;
constexpr float kStreetCut = 4.0f;
constexpr float kCanalFlightRate = 45.0f;
constexpr float kCanalActorSpeed = 51.0f;
constexpr float kCanalLastFrame = 1070.0f;
constexpr float kTurnCut = 2.2f;
constexpr float kGunmanFlyover = 5.4f;
constexpr float kGunmanScopeSettle = 0.55f;
constexpr float kConstructionRate = 30.0f * 0.85f;
constexpr float kChainSceneRate = 30.0f * 0.65f;
constexpr float kChainApproach = 3.1f;
constexpr float kChainCrashFrame = 27.0f;
constexpr float kChainWindow = 7.5f;

Vec3 position(const Mat4& pose) { return {pose[12], pose[13], pose[14]}; }

Mat4 body_pose(const Mat4& path) {
    // CARP scene tracks drive along local +X. Assembled vehicle meshes face local +Z.
    return {-path[8], -path[9], -path[10], 0,
            path[4], path[5], path[6], 0,
            path[0], path[1], path[2], 0,
            path[12], path[13], path[14], 1};
}

Mat4 road_car(const Vec3& pos, const Vec3& direction) {
    return {direction[2], 0, -direction[0], 0, 0, 1, 0, 0,
            direction[0], 0, direction[2], 0, pos[0], pos[1], pos[2], 1};
}

CameraPose authored_camera(const ScenePath& path, float frame) {
    const Mat4 pose = path.pose(frame);
    const Vec3 eye = position(pose);
    return {.eye = eye, .target = eye + Vec3{pose[0], pose[1], pose[2]},
            .up = {pose[4], pose[5], pose[6]}, .fovy = 0.79f};
}

CameraPose fixed_camera(const CarpFile& carp, std::size_t offset) {
    for (const CarpEntry* entry : carp.find("Cams")) {
        const Bytes bytes = carp.payload(*entry, entry->size);
        if (offset > bytes.size() || bytes.size() - offset < 64) continue;
        const auto vector = [&](std::size_t column) {
            const std::size_t p = offset + column * 16;
            return Vec3{load<float>(bytes, p), load<float>(bytes, p + 4), load<float>(bytes, p + 8)};
        };
        const Vec3 eye = vector(3);
        return {.eye = eye, .target = eye + vector(2), .up = vector(1), .fovy = 0.79f};
    }
    throw FormatError("Paris tutorial camera missing");
}

Vec3 unit(const Vec3& value) {
    const float magnitude = length(value);
    return magnitude > 0.0001f ? value * (1.0f / magnitude) : Vec3{0, 0, 1};
}

float opening_cruise_speed(const CarpFile& carp, const AiSpawn& spawn) {
    constexpr std::string_view controller_prefix = "CARP::<<Map>>::{AICo}::";
    if (!spawn.link.starts_with(controller_prefix)) throw FormatError("Paris opening controller missing");
    const auto controller = std::stoul(spawn.link.substr(controller_prefix.size()));
    for (const CarpEntry* entry : carp.find("AICo")) {
        const Bytes bytes = carp.payload(*entry, entry->size);
        if (controller > bytes.size() || bytes.size() - controller < 160) continue;
        // The live opening controllers share a nominal 20 m/s set point (+0x60).
        const float speed = load<float>(bytes, controller + 0x60);
        if (std::isfinite(speed) && speed > 0.0f) return speed;
    }
    throw FormatError("Paris opening controller data missing");
}

}  // namespace

void ParisIntro::PursuitRoad::add(const Vec3& p) {
    if (keys.empty()) {
        keys.push_back({p, 0.0f});
        return;
    }
    const float step = length(p - keys.back().position);
    if (step > 0.01f) keys.push_back({p, keys.back().distance + step});
}

Vec3 ParisIntro::PursuitRoad::point(float along) const {
    const auto upper = std::ranges::upper_bound(keys, along, {}, &Key::distance);
    const auto next = std::clamp(upper, keys.begin() + 1, keys.end() - 1);
    const auto& a = *(next - 1);
    const auto& b = *next;
    const auto ratio = std::clamp((along - a.distance) / (b.distance - a.distance), 0.0f, 1.0f);
    return a.position + (b.position - a.position) * ratio;
}

Mat4 ParisIntro::PursuitRoad::car(float along, float lane, const TrackCollision* collision) const {
    along = std::clamp(along, 0.0f, keys.back().distance);
    const Vec3 offset = point(along + 3.0f) - point(along - 3.0f);
    const Vec3 forward = unit({offset[0], 0, offset[2]});
    const Vec3 right{forward[2], 0, -forward[0]};
    const Vec3 center = point(along);
    if (collision) {
        // The quay is narrow against the canal. Respect its collision deck even
        // where the next route key and lateral lane offset cross the embankment.
        for (const float width : {1.0f, 0.5f, 0.0f}) {
            Vec3 p = center + right * (lane * width);
            GroundHit ground;
            if (collision->ground_below(p + Vec3{0, 2.5f, 0}, ground) && ground.surface != Surface::Water &&
                std::abs(p[1] - (ground.point[1] + 0.73f)) < 0.95f) {
                p[1] = ground.point[1] + 0.73f;
                return road_car(p, forward);
            }
        }
        return road_car(center, forward);
    }
    return road_car(center + right * lane, forward);
}

float ParisIntro::PursuitRoad::distance_at_x(float x) const {
    for (auto next = keys.begin() + 1; next != keys.end(); ++next) {
        const auto& a = *(next - 1);
        if (x < next->position[0]) continue;
        const float width = a.position[0] - next->position[0];
        if (width <= 0.001f) continue;
        const float progress = std::clamp((a.position[0] - x) / width, 0.0f, 1.0f);
        return std::lerp(a.distance, next->distance, progress);
    }
    return keys.back().distance;
}

ParisIntro::ParisIntro(const CarpFile& carp, const MissionData& data, const TrackCollision& collision, Vec3 front_wheel)
    : flight_(ScenePath::load(carp, "path_Helicopter02")),
      flight_out_(ScenePath::load(carp, "path_Helicopter02_1")),
      collision_(collision),
      camera1_(ScenePath::load(carp, "path_Camera01SEQ1")),
      camera2_(ScenePath::load(carp, "path_Camera01SEQ2")),
      camera3_(ScenePath::load(carp, "path_Camera01SEQ3")),
      camera3_seen_from_street_(ScenePath::load(carp, "path_Camera02SEQ3")),
      camera3_seen_from_crane_(ScenePath::load(carp, "path_Camera03SEQ3")),
      camera4_(ScenePath::load(carp, "path_Camera01SEQ4")),
      hench1_(ScenePath::load(carp, "path_STDHenchmenSEQ1")),
      hench1_second_(ScenePath::load(carp, "path_STDHenchmen2SEQ1")),
      hench2_(ScenePath::load(carp, "path_STDHenchmenSEQ2")),
      hench3_(ScenePath::load(carp, "path_STDHenchmen01SEQ3")),
      hench3_second_(ScenePath::load(carp, "path_STDHenchmen02SEQ3")),
      hench4_(ScenePath::load(carp, "path_STDHenchmenSEQ4")),
      cobra2_(ScenePath::load(carp, "path_STDParisCobraSEQ2")),
      cobra3_(ScenePath::load(carp, "path_STDParisCobraSEQ3")),
      chain_fail_camera_(fixed_camera(carp, kChainFailCameraOffset)),
      opening_crash_camera_(fixed_camera(carp, kOpeningCrashCameraOffset)),
      street_rejoin_camera_(fixed_camera(carp, kStreetRejoinCameraOffset)), fleeing_front_wheel_(front_wheel) {
    for (const int slot : {kFleeingCar, kFollowingCar, kOpeningBombVan, kGunmanCar, kCanalPursuer, kCrashCourier,
                           kDominiqueStreet, kDominiqueConstruction,
                           kFirstConstructionPursuer, kSecondConstructionPursuer}) {
        const auto spawn = std::ranges::find(data.ai, slot, &AiSpawn::roster_slot);
        if (spawn == data.ai.end()) throw FormatError("Paris tutorial vehicle missing");
        actors_.push_back({.roster_slot = slot});
        if (slot == kCrashCourier) courier_start_ = spawn->pos;
        OpeningCar* opening = nullptr;
        if (slot == kFleeingCar) opening = &fleeing_;
        if (slot == kFollowingCar) opening = &pursuer_;
        if (slot == kDominiqueStreet) opening = &dominique_;
        if (slot == kOpeningBombVan) opening = &bombvan_;
        if (opening) *opening = {spawn->pos, opening_cruise_speed(carp, *spawn)};
    }
    // el768 stages Dominique, the van and the silver pursuer. The lower-quay
    // road keys join the ramp to the first authored SEQ2 position.
    if (data.route.size() <= 613) throw FormatError("Paris tutorial pursuit road missing");
    for (std::size_t key = 543; key <= 613; ++key) canal_road_.add(data.route[key]);
    canal_road_.add(position(cobra2_.pose(0.0f)));
    turn_exit_road_.add(position(hench2_.pose(hench2_.end_frame())));
    for (std::size_t key : {434, 435, 381, 382, 384, 386}) turn_exit_road_.add(data.route[key]);
    turn_exit_road_.add(position(cobra3_.pose(0.0f)));
    const auto chain = std::ranges::find(data.triggers, kChainElement, &Trigger::element);
    if (chain == data.triggers.end() || chain->radius <= 0) throw FormatError("Paris tutorial chain target missing");
    chain_position_ = chain->pos;
    const auto handoff = std::ranges::find(data.triggers, kHandoffElement, &Trigger::element);
    if (handoff == data.triggers.end()) throw FormatError("Paris chase start missing");
    handoff_position_ = handoff->pos;
    const auto crash = std::ranges::find(data.triggers, kRetryDialogueElement, &Trigger::element);
    if (crash == data.triggers.end()) throw FormatError("Paris missed-shot crash trigger missing");
    opening_crash_position_ = crash->pos + Vec3{0, 0.73f, 0};
    canal_start_frame_ = kOpeningFlightEnd;
    sample();
}

bool ParisIntro::aiming() const { return auto_aim(); }
bool ParisIntro::zooming() const { return aiming(); }
bool ParisIntro::auto_aim() const {
    return phase_ == Phase::Wheel || phase_ == Phase::Pursuer || phase_ == Phase::Chain ||
           (phase_ == Phase::Gunman && phase_seconds_ >= kGunmanScopeSettle);
}
bool ParisIntro::fire_prompt() const { return aiming(); }
bool ParisIntro::at_handoff() const { return active() && phase_ == Phase::Handoff; }
bool ParisIntro::show_rifle() const {
    return phase_ == Phase::WheelCut || phase_ == Phase::Flyover || phase_ == Phase::CanalFlight ||
           phase_ == Phase::GunmanFlyover || phase_ == Phase::ChainRelease ||
           (phase_ == Phase::Gunman && phase_seconds_ < kGunmanScopeSettle) ||
           (phase_ == Phase::Construction && phase_seconds_ * kConstructionRate >=
                camera3_seen_from_street_.end_frame() + camera3_seen_from_crane_.end_frame());
}

const char* ParisIntro::objective() const { return "Protect Dominique"; }

const char* ParisIntro::instruction() const {
    if (phase_ == Phase::Wheel) return "Tutorial: Limited weapon control";
    if (phase_ == Phase::Chain) return "Shoot the chain";
    return "";
}

std::optional<Vec3> ParisIntro::chain_target() const {
    if (phase_ == Phase::Chain) return chain_position_;
    return std::nullopt;
}

void ParisIntro::show_actor(int slot, const Mat4& pose) {
    auto it = std::ranges::find(actors_, slot, &Actor::roster_slot);
    if (it != actors_.end()) {
        const float step = length(position(pose) - position(it->pose));
        if (step < 5.0f) it->distance_travelled += step;
        it->pose = pose;
        it->visible = true;
    }
}

void ParisIntro::set_phase(Phase phase) {
    phase_ = phase;
    phase_seconds_ = 0;
    next_pursuit_burst_ = 0.55f;
    pursuit_tracer_.reset();
}

void ParisIntro::sample_opening_street() {
    // AIEl places all four casts on this straight canal road. Their AICo controllers give
    // separate chase targets. Advance them in their own lanes until the SEQ1 crash takes over.
    constexpr Vec3 along{-0.7071068f, 0, 0.7071068f};
    constexpr Vec3 across{0.7071068f, 0, 0.7071068f};
    constexpr Vec3 chassis_height{0, 0.76f, 0};
    const auto car = [&](const OpeningCar& actor, float boost, float lane, float yaw) {
        const float travel = actor.speed * street_seconds_ + boost;
        return road_car(actor.start + chassis_height + along * travel + across * lane,
                        along * std::cos(yaw) + across * std::sin(yaw));
    };
    const float time = street_seconds_;
    const float distance_closed = 22.0f * -std::expm1(-0.29f * time);
    const float damaged = wheel_hit_at_ >= 0 ? std::max(0.0f, time - wheel_hit_at_) : 0.0f;
    const float drift = 1.0f - std::exp(-damaged * 1.25f);
    const float yaw = 0.44f * std::sin(std::min(3.4f, damaged * 2.3f)) * std::exp(-damaged * 0.60f);
    const float following_hit = pursuer_hit_at_ >= 0 ? std::max(0.0f, time - pursuer_hit_at_) : 0.0f;
    const float following_drift = 1.0f - std::exp(-following_hit * 1.4f);
    const Mat4 fleeing = car(fleeing_, distance_closed - 6.0f * damaged, 2.65f * drift, yaw);
    const Mat4 pursuer = car(pursuer_, time * 1.65f - 6.0f - 1.3f * following_hit,
                            0.75f * std::sin(0.63f * time) - 1.4f * following_drift,
                            -0.28f * std::sin(std::min(3.2f, following_hit * 3.1f)));
    const Mat4 dominique = car(dominique_, 0.0f, -0.77f * std::sin(0.72f * time), 0.0f);
    const Mat4 bombvan = car(bombvan_, 7.0f - time * 1.7f, 1.2f, 0.0f);
    show_actor(kFleeingCar, fleeing);
    show_actor(kFollowingCar, pursuer);
    show_actor(kDominiqueStreet, dominique);
    show_actor(kOpeningBombVan, bombvan);

    helicopter_ = body_pose(flight_.pose(kOpeningFlightStart + street_seconds_ * kOpeningFlightRate));
    const Vec3 eye = transform_point(helicopter_, {-1.15f, 0.35f, 0.2f});
    const Vec3 wheel = transform_point(fleeing, fleeing_front_wheel_);
    const Vec3 pursuing_target = transform_point(pursuer, {0, 0.65f, 0.28f});
    const bool rifle = phase_ == Phase::WheelCut || phase_ == Phase::Flyover;
    Vec3 target = phase_ == Phase::Wheel ? wheel : pursuing_target;
    if (rifle) {
        const float look = std::clamp(phase_seconds_ / 1.15f, 0.0f, 1.0f);
        const float fade = look * look * (3.0f - 2.0f * look);
        const Vec3 previous = phase_ == Phase::WheelCut ? wheel : pursuing_target;
        const Vec3 red = transform_point(dominique, {0, 0.48f, 0.26f});
        target = previous + (red - previous) * fade;
    }
    const float fovy = rifle ? 0.78f : phase_ == Phase::Wheel ? 0.16f : 0.42f;
    camera_ = {.eye = eye, .target = target, .fovy = fovy};
}

void ParisIntro::sample() {
    for (auto& actor : actors_) actor.visible = false;
    gunman_pose_.reset();
    const auto track_actor = [this](int slot, const ScenePath& path, float frame) {
        show_actor(slot, body_pose(path.pose(frame)));
    };
    const float frame = phase_seconds_ * 30.0f;
    switch (phase_) {
        case Phase::Wheel:
        case Phase::WheelCut:
        case Phase::Pursuer:
        case Phase::Flyover:
            sample_opening_street();
            break;
        case Phase::StreetCut: {
            const float shot = phase_seconds_ / kStreetCut * camera1_.end_frame();
            track_actor(kFleeingCar, hench1_, shot);
            track_actor(kFollowingCar, hench1_second_, shot);
            helicopter_ = body_pose(flight_.pose(kOpeningFlightEnd));
            camera_ = authored_camera(camera1_, shot);
            break;
        }
        case Phase::OpeningCrash: {
            // el713 switches to this camera and activates the courier truck
            // before el717 returns to the helicopter and plays M's prompt.
            const float travel = std::min(phase_seconds_, 0.95f) * 22.0f - 20.9f;
            constexpr Vec3 along{-0.7071068f, 0, 0.7071068f};
            constexpr Vec3 across{0.7071068f, 0, 0.7071068f};
            const float impact = std::max(0.0f, phase_seconds_ - 0.95f);
            const Vec3 crash = opening_crash_position_ + along * std::min(3.5f, impact * 5.0f);
            show_actor(kFleeingCar, road_car(crash + along * travel + across * 1.0f,
                along * std::cos(impact * 1.2f) + across * std::sin(impact * 1.2f)));
            show_actor(kFollowingCar, road_car(crash + along * (travel - 5.2f) - across * 1.65f,
                along * std::cos(impact * 0.9f) - across * std::sin(impact * 0.9f)));
            const float approach = std::clamp(phase_seconds_ / 0.95f, 0.0f, 1.0f);
            const Vec3 stopped = opening_crash_position_ + along * 3.5f + across * 0.7f;
            Vec3 from = courier_start_;
            from[1] = stopped[1];
            show_actor(kCrashCourier, road_car(from + (stopped - from) * approach, unit(stopped - from)));
            helicopter_ = body_pose(flight_.pose(canal_start_frame_));
            camera_ = opening_crash_camera_;
            break;
        }
        case Phase::CanalFlight: {
            const float flight_frame = std::min(kCanalLastFrame, canal_start_frame_ + phase_seconds_ * kCanalFlightRate);
            const float t = (flight_frame - canal_start_frame_) / (kCanalLastFrame - canal_start_frame_);
            helicopter_ = body_pose(flight_.pose(flight_frame));
            const Vec3 eye = transform_point(helicopter_, {-1.15f, 0.35f, 0.2f});
            const float projected = canal_road_.distance_at_x(eye[0]);
            const float lead = std::lerp(20.0f, 0.0f, t);
            const float desired = std::min(projected + lead, canal_road_.keys.back().distance);
            if (phase_seconds_ == 0.0f) canal_road_distance_ = desired;
            else canal_road_distance_ += std::clamp(desired - canal_road_distance_, 0.0f, kCanalActorSpeed * kTickDt);
            const float ahead = canal_road_distance_;
            const Mat4 dominique = canal_road_.car(ahead, -1.1f * (1.0f - t), &collision_);
            const Mat4 pursuer = canal_road_.car(ahead - std::lerp(5.5f, 9.0f, t), 2.5f, &collision_);
            const Mat4 van = canal_road_.car(ahead - 18.0f, 0.6f, &collision_);
            show_actor(kDominiqueStreet, dominique);
            show_actor(kCanalPursuer, pursuer);
            show_actor(kOpeningBombVan, van);
            Vec3 target = position(dominique) * 0.72f + position(pursuer) * 0.28f;
            const Vec3 look = target - eye;
            const Vec3 right = unit(cross(look, {0, 1, 0}));
            // Keep the lead car clear of the rifle in the right foreground.
            target -= right * std::min(18.0f, length(look) * 0.30f);
            camera_ = {.eye = eye, .target = target, .fovy = 0.85f};
            break;
        }
        case Phase::TurnCut: {
            const float shot = phase_seconds_ / kTurnCut * camera2_.end_frame();
            track_actor(kDominiqueConstruction, cobra2_, shot);
            track_actor(kGunmanCar, hench2_, shot);
            helicopter_ = body_pose(flight_.pose(kCanalLastFrame));
            camera_ = authored_camera(camera2_, shot);
            break;
        }
        case Phase::Gunman: {
            const float moving = std::min(phase_seconds_, 3.0f);
            helicopter_ = body_pose(flight_.pose(kCanalLastFrame + moving * 30.0f));
            const Mat4 car = turn_exit_road_.car(moving * 19.0f, 0.8f);
            const Mat4 dominique = turn_exit_road_.car(moving * 19.0f + 9.0f, -2.0f);
            show_actor(kDominiqueConstruction, dominique);
            show_actor(kGunmanCar, car);
            gunman_pose_ = car;
            const Vec3 feet = transform_point(car, {0, 0.52f, -0.1f});
            std::copy(feet.begin(), feet.end(), gunman_pose_->begin() + 12);
            const Vec3 eye = transform_point(helicopter_, {-1.15f, 0.35f, 0.2f});
            float t = std::clamp(phase_seconds_ / kGunmanScopeSettle, 0.0f, 1.0f);
            t = t * t * (3.0f - 2.0f * t);
            const float narrow = std::clamp(4.3f / length(feet - eye), 0.064f, 0.19f);
            const Vec3 chase = (position(dominique) + feet) * 0.5f;
            const Vec3 focus = feet + Vec3{0, 0.85f, 0};
            camera_ = {.eye = eye, .target = chase + (focus - chase) * t, .fovy = std::lerp(0.80f, narrow, t)};
            break;
        }
        case Phase::GunmanFlyover: {
            const float t = std::clamp(phase_seconds_ / kGunmanFlyover, 0.0f, 1.0f);
            helicopter_ = body_pose(flight_.pose(std::lerp(gunman_exit_frame_, flight_.end_frame(), t)));
            const float along = std::lerp(gunman_exit_distance_ + 9.0f, turn_exit_road_.keys.back().distance, t);
            const Mat4 dominique = turn_exit_road_.car(along, -2.0f * (1.0f - t));
            show_actor(kDominiqueConstruction, dominique);
            show_actor(kGunmanCar, turn_exit_road_.car(gunman_exit_distance_ + phase_seconds_ * 8.0f, 0.8f));
            const Vec3 eye = transform_point(helicopter_, {-1.15f, 0.35f, 0.2f});
            const Vec3 forward = unit(Vec3{helicopter_[8], 0, helicopter_[10]});
            const Vec3 right = unit(cross(Vec3{0, 1, 0}, forward));
            const Vec3 forward_look = eye + forward * 35.0f - right * 7.0f + Vec3{0, -4, 0};
            const Vec3 target = position(dominique) * (1.0f - t) + forward_look * t;
            camera_ = {.eye = eye, .target = target, .fovy = 0.82f};
            break;
        }
        case Phase::Construction: {
            const float shot = phase_seconds_ * kConstructionRate;
            const float crane_start = camera3_seen_from_street_.end_frame();
            track_actor(kDominiqueConstruction, cobra3_, shot);
            track_actor(kFirstConstructionPursuer, hench3_, shot);
            track_actor(kSecondConstructionPursuer, hench3_second_, shot);
            helicopter_ = body_pose(flight_out_.pose(std::min(shot, cobra3_.end_frame()) * 1.57f));
            if (shot < camera3_.end_frame()) camera_ = authored_camera(camera3_, shot);
            else if (shot < crane_start) camera_ = authored_camera(camera3_seen_from_street_, shot);
            else if (shot < crane_start + camera3_seen_from_crane_.end_frame())
                camera_ = authored_camera(camera3_seen_from_crane_, shot - crane_start);
            else camera_ = {.eye = transform_point(helicopter_, {-1.15f, 0.35f, 0.2f}),
                            .target = chain_position_, .fovy = 0.73f};
            break;
        }
        case Phase::Chain:
        case Phase::ChainRelease: {
            track_actor(kDominiqueConstruction, cobra3_, cobra3_.end_frame());
            track_actor(kSecondConstructionPursuer, hench3_second_, hench3_second_.end_frame());
            const Vec3 from = position(hench3_.pose(hench3_.end_frame()));
            const Vec3 to = position(hench4_.pose(0));
            const float t = std::min(1.0f, chain_approach_seconds_ / kChainApproach);
            Mat4 pursuer = body_pose(hench4_.pose(0));
            pursuer[12] = std::lerp(from[0], to[0], t);
            pursuer[13] = std::lerp(from[1], to[1], t * t * (3.0f - 2.0f * t));
            pursuer[14] = std::lerp(from[2], to[2], t);
            show_actor(kFirstConstructionPursuer, pursuer);
            helicopter_ = body_pose(flight_out_.pose(431.0f + std::min(chain_approach_seconds_ * 30.0f, 60.0f)));
            const Vec3 eye = transform_point(helicopter_, {-1.15f, 0.35f, 0.2f});
            camera_ = {.eye = eye, .target = chain_position_, .fovy = aiming() ? 0.15f : 0.73f};
            break;
        }
        case Phase::ChainPass:
        case Phase::ChainFail: {
            const bool success = phase_ == Phase::ChainPass;
            const float scene_end = success ? 3.25f : 2.0f;
            const float shot = phase_seconds_ * kChainSceneRate;
            helicopter_ = body_pose(flight_out_.pose(491.0f + std::min(frame, 45.0f)));
            if (phase_seconds_ < scene_end) {
                if (success) track_actor(kDominiqueConstruction, cobra3_, cobra3_.end_frame());
                track_actor(kFirstConstructionPursuer, hench4_, success ? shot : 0);
                camera_ = success ? authored_camera(camera4_, shot) : chain_fail_camera_;
            } else {
                const float elapsed = phase_seconds_ - scene_end;
                const Vec3 end = position(cobra3_.pose(cobra3_.end_frame()));
                const Vec3 car{end[0] - 2.0f * elapsed,
                               std::max(handoff_position_[1] + 0.76f, end[1] - 6.2f * elapsed * elapsed),
                               end[2] - 43.0f * elapsed};
                show_actor(kDominiqueConstruction, road_car(car, unit(Vec3{-2, 0, -43})));
                camera_ = street_rejoin_camera_;
            }
            break;
        }
        case Phase::Handoff: {
            const Mat4 end = flight_out_.pose(flight_out_.end_frame());
            helicopter_ = body_pose(end);
            const Vec3 car = handoff_position_ + Vec3{0, 0.8f, 0};
            player_pose_ = road_car(car, {0, 0, -1});
            camera_ = {.eye = car + Vec3{0.15f, 0.85f, -3.5f - phase_seconds_ * 0.70f},
                       .target = car + Vec3{0, 0.65f, -0.6f}, .fovy = 0.70f};
            break;
        }
    }
}

ParisIntro::Result ParisIntro::tick(const PadState& pad, std::vector<SoundEvent>& sfx) {
    if (!active()) return result_;
    input_.push(pad);
    const auto previous = seconds_;
    seconds_ += kTickDt;
    phase_seconds_ += kTickDt;
    shot_seconds_ = std::max(0.0f, shot_seconds_ - kTickDt);
    pursuit_tracer_time_ -= kTickDt;
    if (pursuit_tracer_time_ <= 0.0f) pursuit_tracer_.reset();
    const auto emit = [&](std::string_view name, float volume = 1.0f, bool speech = false) {
        sfx.push_back({std::string(name), camera_.eye, volume, speech});
    };
    if (previous == 0.0f) {
        emit(kParisSniperMusic);
        emit("SFX_par_SniperInit", 0.8f);
    }
    if (previous < 2.9f && seconds_ >= 2.9f) emit("par_r_q_41z.asf", 1.0f, true);
    if (previous < 39.36f && seconds_ >= 39.36f) emit(kParisSniperLoop);
    if (phase_ == Phase::GunmanFlyover && phase_seconds_ >= 2.0f && phase_seconds_ - kTickDt < 2.0f)
        emit("par_r_bond_5.asf", 1.0f, true);
    if (phase_ == Phase::Chain || phase_ == Phase::ChainRelease) chain_approach_seconds_ += kTickDt;
    if (chain_released_) crane_ramp_frame_ = std::min(25.0f, crane_ramp_frame_ + 15.0f * kTickDt);
    const float crash = kChainCrashFrame / kChainSceneRate;
    if (phase_ == Phase::ChainPass && phase_seconds_ >= crash && phase_seconds_ - kTickDt < crash) {
        const Vec3 fall = position(hench4_.pose(kChainCrashFrame));
        sfx.push_back({std::string(kParisPursuerExplosion), fall + Vec3{0, 1.0f, 0}, 1.0f});
    }

    if (phase_ == Phase::Wheel || phase_ == Phase::WheelCut || phase_ == Phase::Pursuer || phase_ == Phase::Flyover) {
        const float limit = phase_ == Phase::Wheel ? 4.2f : phase_ == Phase::Flyover ? kOpeningRoadEnd : kOpeningRoadEnd - 1.65f;
        const float approach = phase_ == Phase::Flyover ? 1.0f : std::clamp((limit - street_seconds_) * 2.0f, 0.0f, 1.0f);
        street_seconds_ = std::min(limit, street_seconds_ + approach * kTickDt);
    }
    if (aiming() && ammo_ > 0 && shot_seconds_ == 0 && input_.pressed(kPadR1)) {
        --ammo_;
        shot_seconds_ = 0.8f;
        emit("SFX_par_SniperFire");
        if (phase_ == Phase::Wheel) {
            wheel_hit_at_ = street_seconds_;
            sfx.push_back({"SFX_TireBlowOut", camera_.target, 1.0f});
            set_phase(Phase::WheelCut);
            emit("par_r_bond_4.asf", 1.0f, true);
        } else if (phase_ == Phase::Pursuer) {
            pursuer_hit_at_ = street_seconds_;
            sfx.push_back({"SFX_TireBlowOut", camera_.target, 0.85f});
            set_phase(Phase::Flyover);
        } else if (phase_ == Phase::Gunman) {
            const float moving = std::min(phase_seconds_, 3.0f);
            gunman_exit_frame_ = kCanalLastFrame + moving * 30.0f;
            gunman_exit_distance_ = moving * 19.0f;
            set_phase(Phase::GunmanFlyover);
        } else if (phase_ == Phase::Chain) {
            chain_released_ = true;
            sfx.push_back({"SFX_par_chainching", chain_position_, 1.0f});
            set_phase(Phase::ChainRelease);
        }
    } else if (shot_seconds_ <= 0.48f && shot_seconds_ > 0.48f - kTickDt) {
        emit("SFX_par_sniperBolt", 0.9f);
    }

    if (phase_ == Phase::Wheel && phase_seconds_ >= kWheelWindow) {
        const auto key = std::ranges::min_element(flight_.positions, {}, [this](const auto& key) {
            Vec3 delta = key.value - opening_crash_position_;
            delta[1] = 0.0f;
            return dot(delta, delta);
        });
        canal_start_frame_ = key->frame;
        set_phase(Phase::OpeningCrash);
    }
    if (phase_ == Phase::OpeningCrash && phase_seconds_ >= 0.95f && phase_seconds_ - kTickDt < 0.95f) {
        sfx.push_back({"SFX_ExplosionTrans", opening_crash_position_, 1.0f});
        sfx.push_back({"SFX_ExplosionTrans", opening_crash_position_ + Vec3{3.3f, 0, -3.3f}, 0.8f});
    }
    if (phase_ == Phase::OpeningCrash && phase_seconds_ >= kOpeningCrash) {
        set_phase(Phase::CanalFlight);
        emit("par_r_m_8.asf", 1.0f, true);
    }
    if (phase_ == Phase::WheelCut && phase_seconds_ >= kWheelReaction) set_phase(Phase::Pursuer);
    if (phase_ == Phase::Flyover && phase_seconds_ >= 1.65f && street_seconds_ >= kOpeningRoadEnd) {
        set_phase(Phase::StreetCut);
        emit(kParisCornerMix, 1.0f, true);
    }
    if (phase_ == Phase::StreetCut && phase_seconds_ >= kStreetCut) {
        set_phase(Phase::CanalFlight);
    }
    if (phase_ == Phase::CanalFlight && canal_start_frame_ + phase_seconds_ * kCanalFlightRate >= kCanalLastFrame)
        set_phase(Phase::TurnCut);
    if (phase_ == Phase::TurnCut && phase_seconds_ >= kTurnCut) set_phase(Phase::Gunman);
    if (phase_ == Phase::GunmanFlyover && phase_seconds_ >= kGunmanFlyover) {
        set_phase(Phase::Construction);
        emit(kParisConstructionMix, 1.0f, true);
    }
    if (phase_ == Phase::Construction && phase_seconds_ >= cobra3_.end_frame() / kConstructionRate + 0.65f)
        set_phase(Phase::Chain);
    if (phase_ == Phase::ChainRelease && phase_seconds_ >= 1.15f && chain_approach_seconds_ >= kChainApproach) {
        set_phase(Phase::ChainPass);
        emit(kParisChainPassMix, 1.0f, true);
    }
    if (phase_ == Phase::Chain && phase_seconds_ >= kChainWindow) {
        set_phase(Phase::ChainFail);
        emit(kParisChainFailMix, 1.0f, true);
    }
    if ((phase_ == Phase::ChainPass && phase_seconds_ >= 5.9f) ||
        (phase_ == Phase::ChainFail && phase_seconds_ >= 3.85f)) {
        set_phase(Phase::Handoff);
    }
    if (phase_ == Phase::Handoff && phase_seconds_ >= 2.3f) result_ = Result::Complete;
    sample();
    if ((phase_ == Phase::CanalFlight || phase_ == Phase::Gunman) && phase_seconds_ >= next_pursuit_burst_) {
        const int firing_slot = phase_ == Phase::CanalFlight ? kCanalPursuer : kGunmanCar;
        const int target_slot = phase_ == Phase::CanalFlight ? kDominiqueStreet : kDominiqueConstruction;
        const auto firing = std::ranges::find(actors_, firing_slot, &Actor::roster_slot);
        const auto target = std::ranges::find(actors_, target_slot, &Actor::roster_slot);
        if (firing != actors_.end() && target != actors_.end() && firing->visible && target->visible) {
            const Vec3 from = transform_point(firing->pose, {0, 0.95f, 0.7f});
            const Vec3 to = transform_point(target->pose, {0.9f, 0.50f, -0.9f});
            pursuit_tracer_ = PursuitTracer{from, to};
            pursuit_tracer_time_ = 0.11f;
            sfx.push_back({"SFX_par_hmachgun1", from, 0.84f});
        }
        next_pursuit_burst_ += 1.45f;
    }
    return result_;
}

}  // namespace nf::driving
