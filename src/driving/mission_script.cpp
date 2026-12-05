#include "driving/mission.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "driving/event_names.hpp"

namespace nf::driving {

// Missions on the generic class that run their own script. The script decides which AI elements are on
// stage and what they are doing; how a car drives, shoots and dies is still the port's AiDriver, chosen by a
// role read off the element's command.

void Mission::start_mission_script(int difficulty) {
    script_ = std::make_unique<ScriptRuntime>(level_.carp());
    script_->set_difficulty(std::clamp(difficulty, 0, 2));
    // Nothing here rides a spline through the scene class yet: this mission's helicopters and cargo plane
    // have their own staging. The scene supplies the decoded records and the audio streams.
    script_scene_ = std::make_unique<ScriptScene>(level_.carp(), [](const AiElement&) { return false; });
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
    if (!script_) return;    const auto box = [](const Vec3& pos, const Vec3& forward, const Vec3& velocity) {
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
    if (name == "EStreamEvent" || name == "EReleaseStream") {
        // Speech and cutscene tracks, once each. The music is still started by the port.
        std::vector<SoundEvent> streams;
        script_scene_->event(event, clock_, &streams);
        // Lines the port's own bridge and extraction staging plays at its own moments are left to it.
        constexpr std::string_view staged[] = {kVanquishBridgeMix, kVanquishCargoMix, kVanquishDispatchRadio,
                                               kVanquishApproachRadio, kVanquishPursuerRadio};
        for (SoundEvent& stream : streams)
            if (stream.bank.empty() && std::ranges::find(staged, stream.name) == std::end(staged) &&
                vanquish_radio_once(stream.name)) {
                stream.pos = session_.player_position();
                sfx_.push_back(std::move(stream));
            }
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
