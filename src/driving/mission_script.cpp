#include "driving/mission.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include "driving/event_names.hpp"

namespace nf::driving {

// Missions on the generic class that run their own script. The script decides which AI elements are on
// stage and what they are doing; how a car drives, shoots and dies is still the port's AiDriver, chosen by a
// role read off the element's command.

namespace {
Vec3 unit_xz(const Vec3& v) {
    const float l = std::sqrt(v[0] * v[0] + v[2] * v[2]);
    return l > 1e-5f ? Vec3{v[0] / l, 0, v[2] / l} : Vec3{0, 0, 1};
}
}  // namespace

void Mission::start_mission_script(int difficulty) {
    script_ = std::make_unique<ScriptRuntime>(level_.carp());
    script_->set_difficulty(std::clamp(difficulty, 0, 2));
    // The cargo plane rides its spline through the scene class; the helicopters keep the port's own routes.
    script_scene_ = std::make_unique<ScriptScene>(level_.carp(), [](const AiElement& e) { return e.model == "plane"; });
    // The fixed cameras EPlayCameraAnim names: a matrix each, looking along its third row.
    for (const auto* entry : level_.carp().find("Cams")) {
        const Bytes cameras = level_.carp().payload(*entry, entry->size);
        for (std::size_t k = 0; k + 64 <= cameras.size(); k += 64) {
            Mat4 pose;
            for (std::size_t i = 0; i < pose.size(); ++i) pose[i] = load<float>(cameras, k + i * 4);
            const Vec3 eye{pose[12], pose[13], pose[14]};
            script_cameras_.push_back(CameraPose{eye, eye + Vec3{pose[8], pose[9], pose[10]}, {pose[4], pose[5], pose[6]}});
        }
    }
    // Every element waits offstage for its EActivateAIElement (they all carry the "deactivated" flag).
    for (AiCar& actor : ai_)
        if (script_scene_->ai().element(actor.roster_slot)) actor.active = false;
    script_->start(*this);
}

// AiDriver's role for an AICo command. Attack modes 13 to 15 chase the player, as does "go to the target"
// (navigate 3) with the player as target; a spline (navigate 5) is scripted flight; a route driven without
// an attack runs away; anything else holds where it is. A command that changes neither mode has no role.
std::optional<AiRole> Mission::role_of_command(int command) const {
    const AiCommand* order = script_scene_ ? script_scene_->ai().command(command) : nullptr;
    if (!order || (order->navigate == 0 && order->attack == 0)) return std::nullopt;
    if (order->navigate == 5) return AiRole::Heli;
    if (order->attack >= 13 && order->attack <= 15) return AiRole::Pursuer;
    if (order->navigate == 3 && order->target_mode == 0) return AiRole::Pursuer;
    if (order->navigate == 4) return AiRole::Fleeing;
    return AiRole::Parked;
}

bool Mission::vanquish_radio_once(std::string_view stream) {
    if (std::ranges::find(played_vanquish_radio_, stream) != played_vanquish_radio_.end()) return false;
    played_vanquish_radio_.emplace_back(stream);
    return true;
}

void Mission::tick_mission_script() {
    if (!script_) return;
    const auto box = [](const Vec3& pos, const Vec3& forward, const Vec3& velocity) {
        ScriptToucher body;
        body.pos = pos;
        body.velocity = velocity;
        body.forward = forward;
        body.right = Vec3{forward[2], 0, -forward[0]};
        body.up = {0, 1, 0};
        // A car's size as the triggers see it is the port's.
        body.radius = 2.5f;
        body.half = {1.0f, 0.8f, 2.3f};
        return body;
    };
    for (AiCar& actor : ai_)
        if (actor.live() && actor.roster_slot >= 0) {
            const Vec3 forward = actor.driver->forward();
            script_->touch(box(actor.driver->position(), forward, forward * actor.driver->speed()),
                           ScriptRuntime::kToucherAi, *this);
        }
    const Vec3 forward = session_.player_forward();
    script_->touch(box(session_.player_position(), forward, forward * session_.player_speed()),
                   ScriptRuntime::kToucherPlayer, *this);
    script_->tick(1.0f / 60.0f, *this);
    // The scene's paths and cameras run on game time, which ESetSimRate slows.
    const float dt = sim_rate_ / 60.0f;
    script_clock_ += dt;
    std::vector<Vec3> impacts;
    script_scene_->tick(dt, script_clock_, session_.player_position(), nullptr, *this, sfx_, impacts);
    // A camera spline played outside a ride (the cargo plane's) is shown as the scene queues it.
    if (script_camera_held_ && !script_riding_)
        if (const auto shot = script_scene_->camera(script_clock_)) {
            const Mat4& c = *shot;
            const Vec3 eye{c[12], c[13], c[14]};
            vanquish_scene_camera_ = CameraPose{.eye = eye, .target = eye + Vec3{c[0], c[1], c[2]},
                                               .up = {c[4], c[5], c[6]}, .fovy = 0.88f};
        }
    // The count on screen while the six of the last wave are hunted (counter 47 counts their deaths).
    if (script_finale_) {
        const int remaining = int(std::ranges::count_if(ai_, [&](const AiCar& actor) {
            return vanquish_finale_target(actor) && actor.live(); }));
        hud_.enemies_remaining = remaining > 0 && state_ == MissionState::Running ? remaining : -1;
        if (remaining == 0) script_finale_ = false;
    }
}

// A scripted ride: while the script has the player's car on a spline (EControlToSpline: the bridge jump),
// the car is the path's own key pose and the view is the script's camera spline, until EControlToPlayer
// hands it back. Triggers and rules keep running, since a trigger along the path is what ends the ride.
bool Mission::tick_script_ride() {
    if (!script_ || !script_scene_) return false;
    if (!script_scene_->player_pose() && !script_riding_) return false;
    const Vec3 before = session_.player_position();
    tick_mission_script();
    if (const auto pose = script_scene_->player_pose()) {
        script_riding_ = true;
        script_ride_pose_ = *pose;
        const Vec3 at{(*pose)[12], (*pose)[13], (*pose)[14]};
        session_.set_scene_car_pose(*pose, (at - before) * 60.0f, false);
        if (const auto shot = script_scene_->camera(script_clock_)) {
            const Mat4& c = *shot;
            const Vec3 eye{c[12], c[13], c[14]};
            vanquish_scene_camera_ = CameraPose{.eye = eye, .target = eye + Vec3{c[0], c[1], c[2]},
                                               .up = {c[4], c[5], c[6]}, .fovy = 0.88f};
        }
        if (hud_.message_timer > 0.0f) hud_.message_timer -= 1.0f / 60.0f;
        hud_.time_s = float(++ticks_) / 60.0f;
        return true;
    }
    // Handed back: land on the road at the path's last pose and carry on under the player's control.
    script_riding_ = false;
    const Vec3 at{script_ride_pose_[12], script_ride_pose_[13], script_ride_pose_[14]};
    Vec3 velocity = (at - before) * 60.0f;
    velocity[1] = 0;
    if (length(velocity) < 1.0f) velocity = Vec3{script_ride_pose_[0], 0, script_ride_pose_[2]} * 18.0f;
    session_.set_scene_car_pose(script_ride_pose_, velocity, true);
    vanquish_scene_camera_.reset();
    vanquish_last_ground_ = session_.player_position();
    vanquish_last_yaw_ = std::atan2(session_.player_forward()[0], session_.player_forward()[2]);
    vanquish_fall_time_ = 0.0f;
    hud_.time_s = float(++ticks_) / 60.0f;
    return true;
}

void Mission::event(const ScriptEvent& event, bool) {
    using Kind = ScriptArg::Kind;
    const std::string_view name = event_name(event.id);
    const auto arg = [&](std::size_t i, Kind kind) -> const ScriptArg* {
        return i < event.args.size() && event.args[i].kind == kind ? &event.args[i] : nullptr;
    };
    const auto actor_of = [&](const ScriptArg* who) {
        return who ? std::ranges::find(ai_, who->index, &AiCar::roster_slot) : ai_.end();
    };
    // The scene takes the path, camera and stream events. Speech and cutscene tracks play once each; the
    // music is still started by the port.
    std::vector<SoundEvent> streams;
    const bool taken = script_scene_->event(event, script_clock_, &streams);
    for (SoundEvent& stream : streams)
        if (stream.bank.empty() && vanquish_radio_once(stream.name)) {
            stream.pos = session_.player_position();
            sfx_.push_back(std::move(stream));
        }
    if (taken) return;
    // The extraction and the finale on the lake (stage 11, on timers 5 and 2).
    if (name == "EForceCarStop" || name == "EEndCarStop") {
        script_car_stop_ = name == "EForceCarStop";
        return;
    }
    if (name == "EPlayCameraAnim") {
        // A cut to one of the track's fixed cameras, held until EEndCameraAnim.
        const std::string& text = event.args.empty() ? std::string() : event.args[0].text;
        const auto at = text.rfind("::");
        const std::size_t index = at == std::string::npos ? script_cameras_.size()
                                                          : std::strtoul(text.c_str() + at + 2, nullptr, 10) / 64;
        if (index < script_cameras_.size()) {
            vanquish_scene_camera_ = script_cameras_[index];
            script_camera_held_ = true;
        }
        return;
    }
    if (name == "EPlayCameraSpline") {
        script_camera_held_ = true;   // shown from the scene's queue each tick
        return;
    }
    if (name == "EEndCameraAnim") {
        if (script_camera_held_ && !script_riding_) vanquish_scene_camera_.reset();
        script_camera_held_ = false;
        return;
    }
    if (name == "EObjectiveDisplayText") {
        // The objective ids' texts are not read; the two this mission shows are named here.
        const int id = event.args.empty() ? 0 : event.args[0].as_int();
        if (id == 8721) {
            objective_ = "Dispatch all enemies";
            message(objective_, 5.0f);
            script_finale_ = true;
        }
        return;
    }
    if (name == "ESetSubtitle") {
        if (!event.args.empty() && event.args[0].as_int() == 8006) message("Welcome aboard, 007.", 4.0f);
        return;
    }
    if (name == "ESetAudioMix") {
        // The one mix the port acts on: the music fading out under the cargo plane.
        const ScriptArg* what = arg(0, Kind::Text);
        if (what && what->text == "music" && script_->stage() == 11)
            sfx_.push_back({std::string(kVanquishFadeMusic), session_.player_position(), 1.0f, false});
        return;
    }
    if (name == "EPlayerWin") {
        if (state_ != MissionState::Running) return;
        state_ = MissionState::Won;
        banner_ = "MISSION COMPLETE";
        hud_.won = true;
        hud_.banner = banner_;
        hud_.enemies_remaining = -1;
        return;
    }
    if (name == "ESetSimRate") {
        // Slow motion for a scripted ride: here it scales the scene's paths and cameras only.
        if (!event.args.empty()) sim_rate_ = std::clamp(event.args[0].as_float(), 0.05f, 4.0f);
        return;
    }
    if (name == "EResetPlayerCarPos") {
        // Puts the car down at a trigger's place, facing the way the trigger does. Ignored once the port's
        // own extraction staging has begun, which moves the car itself.
        const ScriptArg* where = arg(0, Kind::Trigger);
        if (!where || std::size_t(where->index) >= script_->triggers().size() ||
            vanquish_stage_ != VanquishStage::Chase) return;
        const ScriptTrigger& spot = script_->triggers()[std::size_t(where->index)];
        const float yaw = std::atan2(spot.forward[0], spot.forward[2]);
        // The float is taken as a height above the trigger. At the bridge the script uses it to chain two
        // lists: trigger 294 on the ramp resets the car 18 units above trigger 295, which is where the
        // otherwise unreachable sphere trigger 267 hangs, and that one starts the jump. So the place the car
        // is put is offered to the triggers at once, and if that starts a ride the car is not moved at all.
        const Vec3 place = spot.pos + Vec3{0, event.args.size() > 1 ? event.args[1].as_float() : 0.0f, 0};
        ScriptToucher body;
        body.pos = place;
        body.forward = unit_xz(spot.forward);
        body.velocity = body.forward * 18.0f;
        body.right = Vec3{body.forward[2], 0, -body.forward[0]};
        body.up = {0, 1, 0};
        body.radius = 6.0f;
        body.half = {1.0f, 0.8f, 2.3f};
        script_->touch(body, ScriptRuntime::kToucherPlayer, *this);
        if (script_scene_->player_pose()) return;
        session_.place_at_start(place + Vec3{0, 0.5f, 0}, yaw);
        vanquish_last_ground_ = session_.player_position();
        vanquish_last_yaw_ = yaw;
        vanquish_fall_time_ = 0.0f;
        return;
    }
    if (name == "EActivateAIElement") {
        // Waking an element queues its default command.
        const auto actor = actor_of(arg(0, Kind::AiElement));
        if (actor == ai_.end()) return;
        const AiElement* element = script_scene_->ai().element(actor->roster_slot);
        actor->active = true;
        if (const auto role = role_of_command(element ? element->default_command : -1)) actor->driver->set_role(*role);
    } else if (name == "EDeactivateAIElement" || name == "EKillAIElement") {
        // Both take the vehicle off stage here; a killed one is not shown blowing up.
        if (const auto actor = actor_of(arg(0, Kind::AiElement)); actor != ai_.end()) actor->active = false;
    } else if (name == "EAICommand") {
        const ScriptArg* command = arg(0, Kind::AiController);
        const auto actor = actor_of(arg(2, Kind::AiElement));
        if (!command || actor == ai_.end()) return;
        if (const auto role = role_of_command(command->index)) actor->driver->set_role(*role);
    } else if (name == "EChangeMaxTraffic") {
        if (!event.args.empty()) max_traffic_ = std::max(0, event.args[0].as_int());
    } else if (name == "EPlayerLose") {
        // The script's ways to fail: the countdown (timer 0) running out; slowing below 10 a second within 15
        // units of a police car (elements 0, 5, 6 or 30) and not getting back above it before that car's
        // five-second timer reaches one; driving off the mountain; the car destroyed. The wording is the
        // port's; the event's arguments are not decoded.
        if (state_ != MissionState::Running) return;
        state_ = MissionState::Lost;
        const bool arrested = std::ranges::any_of(std::array{6, 7, 8, 9}, [&](int timer) {
            return script_->timer_running(timer) && script_->timer_seconds(timer) <= 1.05f; });
        banner_ = arrested ? "MISSION FAILED - stopped by the police"
                : clock_ > 10.0f && script_->timer_seconds(0) <= 0.2f ? "MISSION FAILED - time expired" : "MISSION FAILED";
        hud_.lost = true;
        hud_.banner = banner_;
    }
}

// SRuleProperty: the one property this script asks about is "SMOK" == "ED" on a police car, true once the
// player's smoke has blinded it.
bool Mission::target_property(int kind, int ai_element, std::uint32_t property, std::int32_t value) {
    if (kind != 4 || property != 0x4b4f4d53 || value != 0x4445) return false;
    const auto actor = std::ranges::find(ai_, ai_element, &AiCar::roster_slot);
    return actor != ai_.end() && actor->smoke_evaded;
}

// Where a rule's target is. An element that is not on stage is where its record puts it.
std::optional<Vec3> Mission::target_position(int kind, int ai_element) {
    if (kind == 0) return session_.player_position();
    if (kind != 4) return std::nullopt;
    const auto actor = std::ranges::find(ai_, ai_element, &AiCar::roster_slot);
    if (actor != ai_.end() && actor->driver && actor->active) return actor->driver->position();
    const AiElement* element = script_scene_ ? script_scene_->ai().element(ai_element) : nullptr;
    return element ? std::optional<Vec3>(element->position) : std::nullopt;
}

float Mission::target_speed(int kind, int ai_element) {
    if (kind == 0) return std::abs(session_.player_speed());
    const auto actor = std::ranges::find(ai_, ai_element, &AiCar::roster_slot);
    return kind == 4 && actor != ai_.end() && actor->driver ? std::abs(actor->driver->speed()) : 0.0f;
}

// SRuleDeath and the health rules ask about AI elements by index. Elements this class does not model
// (soldiers on foot) are reported alive.
float Mission::target_health(int kind, int ai_element) {
    // Kind 0 is the player's car: SRuleHealth watches it fall below 1.
    if (kind == 0) return state_ == MissionState::Lost || !player_weapons_.alive() ? 0.0f : 100.0f;
    if (kind != 4) return 1;
    const auto actor = std::ranges::find(ai_, ai_element, &AiCar::roster_slot);
    if (actor == ai_.end() || !actor->driver) return 1;
    // On the record's own scale, so SRuleDamage's thresholds mean what they did.
    const AiElement* element = script_scene_->ai().element(ai_element);
    const float record = element && element->health > 0 ? element->health : 100.0f;
    const WeaponSet& body = actor->driver->weapons();
    return body.alive() ? record * body.health() / std::max(body.max_health(), 1.0f) : 0.0f;
}

}  // namespace nf::driving
