// Hostage / civilian / guard / mission-script states (docs/spec-arena-ai.md Part 3 §8):
// HostageKiller*, Hostage*, Civilian*, Kiko*, EnemyMission, PartyGirl*, guards, truck,
// castle chat, interrogation, EnemyRunToPoint, scary-object flight, RunToAlarm/PressAlarm.
#include "game/sp_civilian_util.hpp"
#include "game/sp_common.hpp"
#include "game/sp_idle.hpp"
#include "game/sp_states.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace nf::sp {

using namespace nf::drone;

namespace {

int skeleton(Drone& d, const Msg& m) { return skel_common(d, m, kStAttack) ? 1 : 0; }
// Civilians never fight back: impacts route to the scared states instead of Attack.
int civ_skeleton(Drone& d, const Msg& m) { return skel_common(d, m, kStCivilianScared) ? 1 : 0; }

bool sees_armed_opponent(const Drone& d) {
    return (d.sight_flags & sight::kSeen) && opponent_armed(d);
}

bool nightshift_alarm_guard(const Drone& d) {
    const auto level = d.sys->config().level_id;
    return level >= 0x07000009 && level <= 0x0700000b && d.has_beh(0x56);
}

bool approach_tower_patrol(Drone& d) {
    if (!d.nav || d.nav->has_ai_path()) return false;
    const auto& nav = d.nav->network();
    const CelPos feet{d.nav_pos(), nav.find_cel(d.nav_pos())};
    const bool garage = d.sys->config().level_id == 0x07000009;
    const std::string name = "Patrol Path " + std::to_string(sx(d).spec.key4);
    const NavPath* path = nullptr;
    float nearest = std::numeric_limits<float>::infinity();
    for (const auto& candidate : nav.paths()) {
        if (!(candidate.flags & pathflag::kPatrol)) continue;
        if (!garage) {
            if (candidate.name == name) path = &candidate;
            continue;
        }
        // The garage patrols are placed by their start nodes; group numbers
        // are shared between some guards on different loops.
        for (const auto& node : candidate.nodes) {
            const Vec3 delta = node.pos - sx(d).spec.pos;
            const float distance = dot(delta, delta);
            if (distance >= nearest) continue;
            nearest = distance;
            path = &candidate;
        }
    }
    if (!path) return false;
    if (d.nav->assign_ai_path(feet.pos, feet.cel, pathflag::kPatrol, path->index)) return false;

    const NavNode* entry = nullptr;
    const NavNode* closest = nullptr;
    float closest_distance = std::numeric_limits<float>::infinity();
    float distance = std::numeric_limits<float>::infinity();
    for (const NavNode& node : path->nodes) {
        const Vec3 delta = node.pos - feet.pos;
        const float dist = dot(delta, delta);
        if (dist < closest_distance) {
            closest_distance = dist;
            closest = &node;
        }
        if (dist >= distance || node.cel != feet.cel || nav.move_test(feet, {node.pos, node.cel}) != 1) continue;
        distance = dist;
        entry = &node;
    }
    if (!entry) {
        if (!garage || !closest) return false;
        move_to_goal_position(d, closest->pos, .3f);
        if (d.mv.have_dest) anim_call(d, 0, kWalk);
        return d.mv.have_dest;
    }
    // MoveTest already validated this short link within the current room.
    // The normal goal mover would stop two metres short of the patrol node.
    d.mv.dest = entry->pos;
    d.mv.dest_dist = std::hypot(entry->pos[0] - feet.pos[0], entry->pos[2] - feet.pos[2]);
    d.mv.arrive_radius = .15f;
    d.mv.have_dest = true;
    d.mv.route_status = RouteStatus::Straight;
    face_yaw(d, heading_of(entry->pos[0] - feet.pos[0], entry->pos[2] - feet.pos[2]));
    anim_call(d, 0, kWalk);
    return true;
}

bool near_armed_person(const Drone& d) {
    if (!d.has_beh(beh::kSeesOpponents) || (d.sight_flags & sight::kSeen) == 0) return false;
    const auto level = d.sys->config().level_id;
    return nightshift_alarm_guard(d) || level == 0x7000009 || level == 0x700000a || (d.char_class != 0x0d && opponent_armed(d));
}

void react_to_armed_opponent(Drone& d) {
    d.flags |= flag::kSawPlayer;
    if (d.has_beh(beh::kShoutsOnFirstSight) && !(d.flags & flag::kFirstSightShoutSent)) {
        d.alert_flags |= 1;
        alert_others(d, kMsgShoutFirstSight, d.opponent, d.opp_last_known, 0.76f);
        d.flags |= flag::kFirstSightShoutSent;
    }
}

// Walk the AI goal; on arrival (or route failure) enter `arrived`, else play `move_anim`.
bool walk_goal(Drone& d, int arrived, int move_anim = kRun) {
    const int status = move_to_ai_goal(d);
    set_angle_to_dest(d);
    if (status == int(RouteStatus::Following) || status == int(RouteStatus::Approximate) ||
        status == int(RouteStatus::Straight)) {
        anim_call(d, 0, move_anim);
        return false;
    }
    d.set_state(arrived);
    return true;
}

// NDrone2_FindRunToPoint (0x153168): choose a placed AI point of the runner's type.
bool find_run_to_point(Drone& d, int id) {
    const AiPointDef* nearest = nullptr;
    float best = std::numeric_limits<float>::infinity();
    for (const AiPointDef& point : sp_of(d).level().ai_points) {
        if (point.id != id) continue;
        const Vec3 delta = point.pos - d.nav_pos();
        const float distance = dot(delta, delta);
        if (distance >= best) continue;
        nearest = &point;
        best = distance;
    }
    if (!nearest) return false;
    set_ai_goal(d, nearest->pos, nearest->radius);
    const auto status = RouteStatus(move_to_ai_goal(d));
    return status == RouteStatus::Following || status == RouteStatus::Approximate || status == RouteStatus::Straight;
}

bool find_run_to_point(Drone& d) {
    const int type = d.has_beh(0x4e) ? 1 : d.side == kSideFriend ? 9 : d.side == kSideNeutral ? 2 : 0;
    return find_run_to_point(d, type) || (type == 2 && find_run_to_point(d, 1));
}

// NDrone2_SetupHostageKiller (0x144030) binds the nearest unpaired hostage within five metres.
bool pair_hostage(Drone& guard) {
    if (hostage_partner(guard)) return true;
    Drone* nearest = nullptr;
    float distance = 5.0f;
    for (Drone* candidate : sp_of(guard).sp_drones()) {
        if (candidate->dtype != kDtypeHostage || !candidate->alive() || sx(*candidate).partner >= 0 ||
            (candidate->start_channel != 0 && !sp_of(guard).channels.on(candidate->start_channel))) continue;
        const float delta = length(candidate->pos - guard.pos);
        if (delta >= distance) continue;
        nearest = candidate;
        distance = delta;
    }
    if (!nearest) return false;
    sx(guard).partner = nearest->id;
    sx(*nearest).partner = guard.id;
    set_angle_to_obj(guard, TargetRef::drone(nearest->id), 0.0f, true);
    set_angle_to_obj(*nearest, TargetRef::drone(guard.id), 0.0f, true);
    return true;
}

// ---- HostageKiller 0x08: holds the hostage, executes on alert ----------------------------------
int state_hostage_killer(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        if (pair_hostage(d)) anim_call(d, 0, kAimSpecial);
        else d.set_state(kStAttack);
        return 1;
    case kMsgTick:
        if (Drone* hostage = hostage_partner(d)) {
            set_angle_to_obj(d, TargetRef::drone(hostage->id), 0.0f, true);
        } else {
            d.set_state(kStAttack);
        }
        return 1;
    case kMsgFirstSight:
        // DroneVision_HaveOpponentSight starts the eight-second rescue window.
        d.send_self(kMsgHostageKillerOrder, 0, int(d.seconds(8.0f)), nullptr, kStHostageKiller);
        if (auto& music = sp_of(d).on_music_event) music(15, 1);
        return 1;
    case kMsgHostageKillerOrder:
        d.set_state(kStHostageKillerAttack);
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- HostageKillerAttack 0x09 ---------------------------------------------------------------------
int state_hostage_killer_attack(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        alert_status_set(d, AlertStatus::Alert);
        if (!hostage_partner(d)) {
            d.set_state(kStAttack);
            return 1;
        }
        anim_call(d, 0, kAimSpecial);
        d.send_self(kMsgHostageKillerOrder, 0, int(d.seconds(1.0f)), nullptr, kStHostageKillerAttack);
        return 1;
    case kMsgTick:
        sp_of(d).note_attacker(d);
        if (Drone* hostage = hostage_partner(d))
            set_angle_to_obj(d, TargetRef::drone(hostage->id), 0.0f, true);
        else
            d.set_state(kStAttack);
        return 1;
    case kMsgHostageKillerOrder:
        if (hostage_partner(d)) anim_call(d, 0, kShoot, 0, 0, kMsgAnimResume);
        else d.set_state(kStAttack);
        return 1;
    case kMsgAnimResume:
        if (Drone* hostage = hostage_partner(d)) d.send_to(hostage->id, kMsgHostageExecuted);
        d.set_state(kStAttack);
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- Hostage 0x0a: cower; HostageDie 0x0b: killed by the killer --------------------------------------
int state_hostage(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        alert_status_set(d, AlertStatus::Scared);
        anim_call(d, 0, kCrouch);
        return 1;
    case kMsgTick:
        if (Drone* guard = hostage_partner(d)) {
            set_angle_to_obj(d, TargetRef::drone(guard->id), 0.0f, true);
        } else {
            d.set_state(kStHostageSaved);
        }
        return 1;
    case kMsgHostageExecuted:
        d.set_state(kStHostageDie);
        return 1;
    default:
        if (d.health <= 0.0f) {
            d.set_state(kStHostageDie);
            return 1;
        }
        // NDrone2_DSTATE_Hostage handles impacts and explosives but leaves combat alerts unhandled.
        return skel_impact(d, m, kStHostage) || skel_explosive(d, m, kStHostage);
    }
}

int state_hostage_die(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        d.health = 0.0f;
        d.ghost = true;
        on_init_death(d);
        if (d.has_beh(0x53)) mission_fail(d, 0x9, 0x04000034);
        anim_call(d, 0, kDeath, 0, kStHostageDead);
        return 1;
    }
    return 1;
}

// ---- HostageSaved 0x0c / HostageIdle 0x0d / HostageHide 0x0e / HostageDead 0x0f ------------------------
int state_hostage_saved(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter: {
        SpExt& hostage = sx(d);
        auto& sp = *hostage.sp;
        if (Drone* guard = d.sys->find(hostage.partner)) sx(*guard).partner = -1;
        hostage.partner = -1;
        alert_status_set(d, AlertStatus::Relaxed);
        // DroneFunc_HostageSaved (0x1441c0) credits the hostage on DIVars key 6.
        const int rescue_channel = hostage.spec.alt_channel;
        if (!hostage.hostage_saved && !sp.channels.on(rescue_channel)) {
            hostage.hostage_saved = true;
            sp.channels.set(rescue_channel, true);
            ++sp.hostages_saved;
            if (sp.on_music_event) sp.on_music_event(16, 1);
            const auto level = sp.config().level_id;
            if (sp.on_text && (level == 0x07000002 || level == 0x07000003))
                sp.on_text(sp.hostages_saved == 1 ? 0x0200004f : 0x02000050);
        }
        if (rescue_channel == 0) {
            d.set_state(near_armed_person(d) ? kStHostageHide : kStHostageIdle);
        } else if (find_run_to_point(d)) {
            d.initial_state = kStHostageHide;
            d.set_state(kStHostageGoToGoalPosition);
            anim_call(d, 0, kRun);
        } else {
            d.set_state(kStHostageHide);
        }
        return 1;
    }
    case kMsgTick:
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

int state_hostage_idle(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick:
        stand_idle_anim(d, true);
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

int state_hostage_hide(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        d.flags |= flag::kAware;
        anim_call(d, 0, kCrouch);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return civ_skeleton(d, m);
}

int state_hostage_dead(Drone& d, const Msg& m) {
    if (m.id == kMsgEnter) {
        d.flags |= flag::kDisabled;
        d.timer1 = {d.now() + d.seconds(10.0f), 0};
    }
    if (m.id == kMsgTimer1) d.set_state(kStFade);
    return 1;
}

// ---- HostageGoToGoalPosition 0x64: freed hostage walks out ----------------------------------------------
int state_hostage_goto_goal(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        return 1;
    case kMsgTick:
        walk_goal(d, d.initial_state, kRun);
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

// ---- CivilianInit 0x10 / Civilian 0x11 ----------------------------------------------------------------------
int state_civilian_init(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(kStCivilian);
        return 1;
    }
    return civ_skeleton(d, m);
}

int state_civilian(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        if (d.char_class == 0x0d) { d.set_state(kStPartyGirl); return 1; }
        if (d.char_class == 0x0f) { d.set_state(kStTruckDriverIdle); return 1; }
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick: {
        if (near_armed_person(d)) {
            react_to_armed_opponent(d);
            if (d.char_class == 0x10) {
                d.side = kSideEnemy;
                d.set_state(kStAttack);
            } else if (d.has_beh(0x56) && !alarm_raised(d)) {
                d.set_state(nightshift_alarm_guard(d) ? kStCivilianChallenge : kStRunToAlarm);
            } else {
                civilian_scare(d);
            }
            return 1;
        }
        const auto level = d.sys->config().level_id;
        if ((level == 0x07000009 || level == 0x0700000a) && nightshift_alarm_guard(d) &&
            approach_tower_patrol(d)) return 1;
        update_patrol_route(d);
        return 1;
    }
    default:
        return civ_skeleton(d, m);
    }
}

// ---- CivilianScared 0x12 / CivilianHiding 0x13 / CivilianPatrol 0x14 ---------------------------------------------
int state_civilian_scared(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        talk(d, Speech::CivilianScared);
        anim_call(d, 0, kStandAlertLook);
        set_idle_timeout(d, 2, 2);
        return 1;
    case kMsgTimeout:
        d.set_state(kStCivilianHiding);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

int state_civilian_hiding(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kCrouch);
        set_idle_timeout(d, 10, 10);
        return 1;
    case kMsgTimeout:
        d.set_state(kStCivilianPatrol);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

int state_civilian_patrol(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        return 1;
    case kMsgTick:
        if (d.shot_at) {
            civilian_scare(d);
            return 1;
        }
        update_patrol_route(d);
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

// ---- CivilianMission 0x16 / MissionWait 0x17: scripted walk with channel gates ---------------------------------------
int state_civilian_mission(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        if (d.char_class == 0x13) { d.set_state(kStKikoMission); return 1; }
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        if ((!d.nav || !d.nav->mission_route().valid()) && d.has_beh(0x1d))
            assign_ai_path(d, pathflag::kMission);
        walk_idle_anim(d, false);
        return 1;
    case kMsgTick: {
        if (d.shot_at) {
            civilian_scare(d);
            return 1;
        }
        if (near_armed_person(d)) {
            react_to_armed_opponent(d);
            if (d.char_class == 0x10) {
                d.side = kSideEnemy;
                d.set_state(kStAttack);
                return 1;
            }
            civilian_scare(d);
            return 1;
        }
        NodeRef reached;
        const auto result = static_cast<RouteStatus>(follow_ai_path(d, &reached));
        if (reached.valid() && d.alertness < 0.33f &&
            (d.sys->nav()->paths()[reached.path].nodes[reached.node].flags & nodeflag::kWait)) {
            d.set_state(kStCivilianMissionWait);
        } else if (result == RouteStatus::Arrived) {
            d.behaviour[d.active_behaviour].set(0x1d, 0);
            d.set_state(kStCivilian);
        } else if (result == RouteStatus::Following || result == RouteStatus::Straight) {
            walk_idle_anim(d, true);
        } else {
            stand_idle_anim(d, true);
        }
        return 1;
    }
    default:
        return civ_skeleton(d, m);
    }
}

int state_civilian_mission_wait(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        d.mv.have_dest = false;
        stand_idle_anim(d, false);
        d.timer1 = {d.now() + d.seconds(2.0f), 0};
        return 1;
    case kMsgTimer1:
        d.set_state(kStCivilianMission);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

// ---- KikoMission 0x19 / KikoMissionRun 0x1a ------------------------------------------------------------------------------
int state_kiko_mission(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        refind_mission_path(d);
        return 1;
    case kMsgTick:
        walk_goal(d, kStKikoMissionRun, kWalk);
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

int state_kiko_mission_run(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        refind_mission_path(d);
        return 1;
    case kMsgTick:
        walk_goal(d, kStKikoMission, kRun);
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

// ---- EnemyMission 0x1b: enemy walks the mission route, engages on sight ------------------------------------------------------
int state_enemy_mission(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        refind_mission_path(d);
        return 1;
    case kMsgTick: {
        const int next = enemy_look_for_opponent(d);
        if (next != 0) {
            d.set_state(next);
            return 1;
        }
        walk_goal(d, kStReturnToPatrolPath, kWalk);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

// ---- PartyGirlInit 0x2e / PartyGirl 0x2f ---------------------------------------------------------------------------------------
int state_party_girl_init(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        if (d.has_beh(0x1d) && assign_ai_path(d, pathflag::kMission))
            d.set_state(kStCivilianMission);
        else {
            d.behaviour[d.active_behaviour].set(0x1d, 0);
            d.set_state(kStPartyGirl);
        }
        return 1;
    }
    return civ_skeleton(d, m);
}

int state_party_girl(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        if (d.char_class == 0x12) { d.set_state(kStCivilian); return 1; }
        if (assign_ai_path(d, pathflag::kPatrol)) { d.set_state(kStCivilianPatrol); return 1; }
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick:
        if (near_armed_person(d)) {
            react_to_armed_opponent(d);
            if (d.has_beh(beh::kFailsMissionOnFirstSight)) mission_fail(d, 0xb);
            civilian_scare(d);
            return 1;
        }
        stand_idle_anim(d, true);
        return 1;
    default:
        return civ_skeleton(d, m);
    }
}

// ---- CivilianGuard 0x30 / CivilianDoorGuard 0x31 -----------------------------------------------------------------------------------
int state_civilian_guard(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        d.initial_state = kStAttack;
        anim_call(d, 0, d.alertness >= 0.66f ? kStandAlert : kStandIdle1);
        return 1;
    case kMsgLeave:
        d.side = kSideEnemy;
        return 1;
    case kMsgTick: {
        if (near_armed_person(d) || sees_armed_opponent(d)) {
            react_to_armed_opponent(d);
            d.set_state(kStAttack);
        }
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

// ---- AmbushInit 0x37 / AmbushWait 0x38: walk to the ambush node, hold crouched until tripped ----
int state_ambush_init(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        refind_mission_path(d);
        return 1;
    }
    if (m.id == kMsgTick) {
        walk_goal(d, kStAmbushWait, kRun);
        return 1;
    }
    return skeleton(d, m);
}

int state_ambush_wait(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kCrouch);
        return 1;
    case kMsgTick: {
        const int next = enemy_look_for_opponent(d);
        if (next != 0) d.set_state(next);   // sprung: straight to Attack
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

struct DoorGuardSlot : SlotBase {
    int zone = 0;
    Vec3 front{}, across{};
    float width = 0.0f;
};

void pair_door_guards(Drone& d) {
    if (sx(d).door_partner != -1) return;
    Drone* partner = nullptr;
    float nearest = 1000.0f;
    for (Drone* candidate : sp_of(d).sp_drones()) {
        if (candidate == &d || candidate->dtype != 0x16 || !candidate->alive() || candidate->hidden ||
            sx(*candidate).door_partner != -1 ||
            (candidate->start_channel != 0 && !sp_of(d).channels.on(candidate->start_channel))) continue;
        const Vec3 gap = sx(*candidate).spec.pos - sx(d).spec.pos;
        const float distance = std::hypot(gap[0], gap[2]);
        if (std::abs(gap[1]) < 2.0f && distance > 0.01f && distance < nearest) {
            nearest = distance;
            partner = candidate;
        }
    }
    if (!partner) return;
    sx(d).door_partner = partner->id;
    sx(*partner).door_partner = d.id;
    Vec3 across = (sx(*partner).spec.pos - sx(d).spec.pos) * (1.0f / nearest);
    across[1] = 0.0f;
    Vec3 front{across[2], 0.0f, -across[0]};
    if (dot(front, d.forward()) < 0) front = front * -1.0f;
    auto& a = sx(d).slot<DoorGuardSlot>();
    auto& b = sx(*partner).slot<DoorGuardSlot>();
    a.front = b.front = front;
    a.across = across;
    b.across = across * -1.0f;
    a.width = b.width = nearest;
}

int state_civilian_door_guard(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        pair_door_guards(d);
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        d.initial_state = kStAttack;
        anim_call(d, 0, kStandIdle1);
        return 1;
    case kMsgLeave:
        d.side = kSideEnemy;
        return 1;
    case kMsgTick: {
        if (near_armed_person(d)) {
            react_to_armed_opponent(d);
            d.set_state(kStAttack);
            return 1;
        }
        // NDrone2_DoorGuardHandler uses the paired guards as posts for a restricted doorway.
        auto& post = sx(d).slot<DoorGuardSlot>();
        const Vec3 delta = d.opp_vec + d.pos - sx(d).spec.pos;
        const float across = dot(post.across, delta), front = dot(post.front, delta);
        int zone = 0;
        if (d.opponent.valid() && post.width > 0 && std::abs(d.opp_vec[1]) <= 2.0f && across >= 0 &&
            across <= post.width && front >= -6.0f && front < 6.0f)
            zone = front < 0 ? 3 : (front < 2.0f ? 2 : 1);
        if (zone > 0) set_angle_to_obj(d, d.opponent, 0.0f);
        if (zone == post.zone) return 1;
        post.zone = zone;
        if (zone == 3) {
            sp_of(d).speak_line(d, 0x8f + int(d.sys->rand_int(4)));
            mission_fail(d, 0xc);
            d.set_state(kStAttack);
        } else if (zone == 2) {
            sp_of(d).speak_line(d, 0x4f + int(d.sys->rand_int(2)));
            anim_call(d, 0, kWave, 1);
        } else {
            anim_call(d, 0, kStandIdle1);
        }
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

// ---- TruckDriver 0x32..0x35 --------------------------------------------------------------------------------------------------------
int state_truck_driver_init(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(kStTruckDriverIdle);
        return 1;
    }
    return skeleton(d, m);
}

int state_truck_driver_init_alert(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(kStTruckDriverMission);
        return 1;
    }
    return skeleton(d, m);
}

int state_truck_driver_idle(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick: {
        const int next = enemy_look_for_opponent(d);
        if (next != 0) d.set_state(next);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

int state_truck_driver_mission(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        refind_mission_path(d);
        return 1;
    case kMsgTick:
        walk_goal(d, kStTruckDriverIdle, kWalk);
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- CastleChatGuard1 0x36: paired chat, flees to alarm on gunfire ----------------------------------------------------------------------
int state_castle_chat_guard(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        stand_idle_anim(d, false);
        set_idle_timeout(d, 6, 6);
        return 1;
    case kMsgTimeout:
        talk(d, Speech::Patrol);   // chat beat with the door partner
        set_idle_timeout(d, 6, 6);
        return 1;
    case kMsgTick: {
        const int next = enemy_look_for_opponent(d);
        if (next != 0) d.set_state(next);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

// ---- Interrogation 0x39..0x3d --------------------------------------------------------------------------------------------------------------
int state_interogate_assist(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kStandAlert);
        return 1;
    }
    if (m.id == kMsgTick) {
        d.set_state(kStInterogateAssistWait);
        return 1;
    }
    return skeleton(d, m);
}

int state_interogate_assist_wait(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        stand_idle_anim(d, false);
        set_idle_timeout(d, 8, 8);
        return 1;
    case kMsgTimeout:
        d.set_state(kStInterogateAssist);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_interogator(Drone& d, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(kStInterogate);
        return 1;
    }
    return skeleton(d, m);
}

int state_interogate(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kChallenge);
        set_idle_timeout(d, 10, 5);
        return 1;
    case kMsgTimeout:
        d.set_state(kStInterogateWalk);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_interogate_walk(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        refind_mission_path(d);
        return 1;
    case kMsgTick:
        walk_goal(d, kStInterogate, kWalk);
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- CivilianChallenge 0x3e ----------------------------------------------------------------------------------------------------------------
int state_civilian_challenge(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        if (d.opponent.valid()) set_angle_to_obj(d, d.opponent, 0.0f, true);
        if (nightshift_alarm_guard(d)) {
            stop(d);
            sp_of(d).speak_line(d, 0xc3 + int(d.sys->rand_int(9)));
            const bool can_point = anim_can_do(d, kChallenge);
            anim_call(d, 0, kChallenge, 0, 0, can_point ? kMsgTimeout : 0);
            // The PS2 advances on animation completion. Keep a timed exit for missing clips.
            d.send_self(kMsgTimeout, 0, int(d.seconds(can_point ? 5.5f : 1.25f)), nullptr, kStCivilianChallenge);
            return 1;
        }
        anim_call(d, 0, kChallenge);
        talk(d, Speech::Other);   // "Hold it right there"
        set_idle_timeout(d, 4, 2);
        return 1;
    case kMsgTimeout: {
        if (nightshift_alarm_guard(d)) {
            d.set_state(alarm_raised(d) ? kStAttack : kStRunToAlarm);
            return 1;
        }
        // Stood down or escalated: unarmed opponent -> back to post, else attack.
        if (d.opponent.valid() && opponent_armed(d)) d.set_state(kStAttack);
        else d.set_state(d.initial_state);
        return 1;
    }
    case kMsgTick:
        return 1;
    default:
        if (nightshift_alarm_guard(d)) return skel_impact(d, m, kStCivilianChallenge) ||
                                             skel_explosive(d, m, kStCivilianChallenge);
        return skeleton(d, m);
    }
}

// ---- EnemyRunToPoint 0x85 (0x168910) ---------------------------------------------------------------
int state_enemy_run_to_point(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter: {
        d.flags |= flag::kAware;
        alert_status_set(d, AlertStatus::Alert);
        if (d.has_beh(0x56)) {
            d.set_state(nightshift_alarm_guard(d) && !alarm_raised(d) ? kStCivilianChallenge : kStRunToAlarm);
            return 1;
        }
        int next = kStAttack;
        const auto level = d.sys->config().level_id;
        if ((level == 0x07000041 || (level >= 0x07000011 && level <= 0x07000013)) &&
            !(d.flags & flag::kAlertedByNoise)) {
            if (d.alertness < 0.66f) next = kStIdle;
            else if (d.alertness < 1.0f) next = kStAlert;
        }
        d.initial_state = next;
        if (find_run_to_point(d)) {
            sx(d).return_state = std::uint16_t(next);
            next = d.side == kSideEnemy ? kStGoToGoalPosition : kStHostageGoToGoalPosition;
            anim_call(d, 0, kRun);
        }
        d.set_state(next);
        return 1;
    }
    case kMsgTick: {
        const int next = enemy_look_for_opponent(d);
        if (next != 0) d.set_state(next);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

// ---- RunAwayFromObject 0x86 / HideFromScaryObject 0x87 / RecoverFromScaryObject 0x88 ----------------------------------------------------------
// DroneFunc_ConsiderExplosive fills SpExt::scary; these run the flight.
int state_run_away(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter: {
        d.flags |= flag::kAware;
        SpExt& e = sx(d);
        e.scared_hiding = true;
        set_ai_goal(d, e.scary.pos, e.scary.radius);
        anim_call(d, 0, kRun);
        return 1;
    }
    case kMsgTick: {
        SpExt& e = sx(d);
        if (d.now() >= e.scary.until) {
            d.set_state(kStRecoverFromScaryObject);
            return 1;
        }
        walk_goal(d, kStHideFromScaryObject, kRunFast);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

int state_hide_from_scary(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kCrouch);
        return 1;
    case kMsgTick: {
        SpExt& e = sx(d);
        if (d.now() >= e.scary.until) d.set_state(kStRecoverFromScaryObject);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

int state_recover_from_scary(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        SpExt& e = sx(d);
        e.scared_hiding = false;
        refind_mission_path(d);   // NDrone2_ReFindMissionPath
        d.set_state(e.scary.return_state != 0 ? e.scary.return_state : d.initial_state);
        return 1;
    }
    return skeleton(d, m);
}

// ---- RunToAlarm 0x89 / PressAlarm 0x8a / DonePressAlarm 0x8b -------------------------------------------------------------------------------
// DTYPE 0xe AlarmRaiser: run to the alarm point, raise it, stand down.
int state_run_to_alarm(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter: {
        d.flags |= flag::kAware;
        SpExt& e = sx(d);
        e.running_to_alarm = true;
        if (!find_alarm_point(d)) {
            e.running_to_alarm = false;
            d.set_state(kStAttack);
            return 1;
        }
        alert_status_set(d, AlertStatus::Alert);
        return 1;
    }
    case kMsgTick: {
        if (alarm_raised(d)) {   // someone else got there first
            sx(d).running_to_alarm = false;
            d.set_state(kStAttack);
            return 1;
        }
        const auto& goal = sx(d).ai_goal;
        const float distance = distance_to_ai_point(d);
        if (distance <= goal.radius && std::abs(d.feet()[1] - goal.pos[1]) <= 0.5f) {
            d.set_state(kStPressAlarm);
            return 1;
        }
        move_to_ai_goal(d);
        if (d.mv.have_dest) {
            anim_call(d, 0, kRun);
        } else if (distance < 4.0f) {
            // Approximate routes can end at the nearest nav node before reaching the panel.
            const Vec3 chest{0.0f, 0.8f, 0.0f};
            if (d.sys->collision().line_of_sight(d.feet() + chest, goal.pos + chest, pick::kIgnoreGhost)) {
                face_yaw(d, heading_of(goal.pos[0] - d.pos[0], goal.pos[2] - d.pos[2]));
                d.mv.have_dest = true;
                anim_call(d, 0, kWalk);
            }
        }
        return 1;
    }
    default:
        return skel_impact(d, m, kStRunToAlarm) || skel_explosive(d, m, kStRunToAlarm);
    }
}

int state_press_alarm(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        stop(d);
        d.mv.dest_angle = sx(d).alarm_yaw;
        anim_call(d, 0, kStandAlert);
        d.send_self(kMsgTimer1, 0, int(d.seconds(3.0f)), nullptr, kStPressAlarm);
        return 1;
    case kMsgTimer1:
        anim_call(d, 0, kAlarmActivate);
        d.send_self(kMsgAnimResume, 0, int(d.seconds(0.5f)), nullptr, kStPressAlarm);
        return 1;
    case kMsgAnimResume:
        if (auto& press = sp_of(d).on_alarm_pressed; press && !press(sx(d).ai_goal.pos)) {
            sx(d).running_to_alarm = false;
            d.set_state(kStAttack);
            return 1;
        }
        d.set_state(kStDonePressAlarm);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skel_impact(d, m, kStPressAlarm) || skel_explosive(d, m, kStPressAlarm);
    }
}

int state_done_press_alarm(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        SpExt& e = sx(d);
        e.running_to_alarm = false;
        sp_of(d).alarm_raised = true;   // DroneFunc_CheckAlarmRaised now trips level-wide
        d.set_state(kStAttack);
        return 1;
    }
    return skeleton(d, m);
}

}  // namespace

void register_civilian_states() {
    using drone::register_state;
    register_state(kStHostageKiller, "HostageKiller", state_hostage_killer);
    register_state(kStHostageKillerAttack, "HostageKillerAttack", state_hostage_killer_attack);
    register_state(kStHostage, "Hostage", state_hostage);
    register_state(kStHostageDie, "HostageDie", state_hostage_die);
    register_state(kStHostageSaved, "HostageSaved", state_hostage_saved);
    register_state(kStHostageIdle, "HostageIdle", state_hostage_idle);
    register_state(kStHostageHide, "HostageHide", state_hostage_hide);
    register_state(kStHostageDead, "HostageDead", state_hostage_dead);
    register_state(kStHostageGoToGoalPosition, "HostageGoToGoalPosition", state_hostage_goto_goal);
    register_state(kStCivilianInit, "CivilianInit", state_civilian_init);
    register_state(kStCivilian, "Civilian", state_civilian);
    register_state(kStCivilianScared, "CivilianScared", state_civilian_scared);
    register_state(kStCivilianHiding, "CivilianHiding", state_civilian_hiding);
    register_state(kStCivilianPatrol, "CivilianPatrol", state_civilian_patrol);
    register_state(kStCivilianMission, "CivilianMission", state_civilian_mission);
    register_state(kStCivilianMissionWait, "CivilianMissionWait", state_civilian_mission_wait);
    register_state(kStKikoMission, "KikoMission", state_kiko_mission);
    register_state(kStKikoMissionRun, "KikoMissionRun", state_kiko_mission_run);
    register_state(kStEnemyMission, "EnemyMission", state_enemy_mission);
    register_state(kStPartyGirlInit, "PartyGirlInit", state_party_girl_init);
    register_state(kStPartyGirl, "PartyGirl", state_party_girl);
    register_state(kStCivilianGuard, "CivilianGuard", state_civilian_guard);
    register_state(kStCivilianDoorGuard, "CivilianDoorGuard", state_civilian_door_guard);
    register_state(kStTruckDriverInit, "TruckDriverInit", state_truck_driver_init);
    register_state(kStTruckDriverInitAlert, "TruckDriverInitAlert", state_truck_driver_init_alert);
    register_state(kStTruckDriverIdle, "TruckDriverIdle", state_truck_driver_idle);
    register_state(kStTruckDriverMission, "TruckDriverMission", state_truck_driver_mission);
    register_state(kStCastleChatGuard1, "CastleChatGuard1", state_castle_chat_guard);
    register_state(kStInterogateAssist, "InterogateAssist", state_interogate_assist);
    register_state(kStInterogateAssistWait, "InterogateAssistWait", state_interogate_assist_wait);
    register_state(kStInterogator, "Interogator", state_interogator);
    register_state(kStInterogate, "Interogate", state_interogate);
    register_state(kStInterogateWalk, "InterogateWalk", state_interogate_walk);
    register_state(kStCivilianChallenge, "CivilianChallenge", state_civilian_challenge);
    register_state(kStEnemyRunToPoint, "EnemyRunToPoint", state_enemy_run_to_point);
    register_state(kStRunAwayFromObject, "RunAwayFromObject", state_run_away);
    register_state(kStHideFromScaryObject, "HideFromScaryObject", state_hide_from_scary);
    register_state(kStRecoverFromScaryObject, "RecoverFromScaryObject", state_recover_from_scary);
    register_state(kStRunToAlarm, "RunToAlarm", state_run_to_alarm);
    register_state(kStPressAlarm, "PressAlarm", state_press_alarm);
    register_state(kStDonePressAlarm, "DonePressAlarm", state_done_press_alarm);
    // Ambush pair (AmbushInit picks the node, AmbushWait holds it until tripped).
    register_state(kStAmbushInit, "AmbushInit", state_ambush_init);
    register_state(kStAmbushWait, "AmbushWait", state_ambush_wait);
}

}  // namespace nf::sp
