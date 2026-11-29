#include "game/sp_civilian_util.hpp"
#include "game/sp_common.hpp"
#include "game/sp_idle.hpp"
#include "game/sp_states.hpp"

#include <cmath>

namespace nf::sp {

using namespace nf::drone;

namespace {

int skeleton(Drone& d, const Msg& m) { return skel_common(d, m, kStAttack) ? 1 : 0; }

int lead_reaction(Drone& d, const Msg& m) {
    // The escort states handle hits and explosions with the current state as
    // their return point. Enemy alert broadcasts must not replace the route.
    return skel_impact(d, m, d.state()) || skel_explosive(d, m, d.state());
}

bool walk_goal(Drone& d, int arrived, int move_anim = kWalk) {
    const int status = move_to_ai_goal(d);
    set_angle_to_dest(d);
    if (status == int(RouteStatus::Following) || status == int(RouteStatus::Straight)) {
        anim_call(d, 0, move_anim);
        return false;
    }
    d.set_state(arrived);
    return true;
}

// Player distance (2-D) for the lead/follow spacing.
float player_dist(const Drone& d) {
    const Vec3 tp = target_pos(*d.sys, player_target());
    const Vec3 f = d.feet();
    const float dx = f[0] - tp[0], dz = f[2] - tp[2];
    return std::sqrt(dx * dx + dz * dz);
}

bool player_in_way(const Drone& d) {
    const Vec3 to = target_pos(*d.sys, player_target()) - d.pos;
    const float dist = std::hypot(to[0], to[2]);
    return dist < 3.0f && dot(d.forward(), to) > dist * 0.8660254f; // BondWithinAngle: 30 degrees
}

bool escort_threat_visible(Drone& d, float radius) {
    if (d.sys->config().blind_drones || !d.has_beh(0x50)) return false;
    for (const auto& candidate : d.sys->drones()) {
        const Drone& enemy = *candidate;
        const int weapon = enemy.weapon;
        if (enemy.side != kSideEnemy || !enemy.alive() || enemy.hidden || (enemy.flags & flag::kActive) == 0)
            continue;
        if (weapon <= 1 || weapon == 71 || (weapon >= 72 && weapon < 106)) continue;
        const Vec3 to = enemy.pos - d.pos;
        if (dot(to, to) <= radius * radius && can_see_object(d, TargetRef::drone(enemy.id), 5)) return true;
    }
    return false;
}

// ---- AllyLeadInit 0x1c --------------------------------------------------------------------------------
int state_ally_lead_init(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        if (d.has_beh(0x1d)) assign_ai_path(d, pathflag::kMission);
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick:
        if (player_dist(d) <= 3.0f)
            d.set_state(d.nav && d.nav->has_ai_path() ? kStAllyLeadWait : kStAllyLeadDone);
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyLead 0x1d: walk the route, wait when the player lags -------------------------------------------------
int state_ally_lead(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        return 1;
    case kMsgTick: {
        // AllyLead uses its own nearby armed-drone check. Combat sight persists
        // after a guard goes behind cover and includes threats far off the route.
        if (escort_threat_visible(d, 10.0f)) {
            stop(d);
            d.set_state(kStAllyLeadHide);
            return 1;
        }
        if (player_dist(d) > 12.0f) {   // player lagging behind: hold
            d.set_state(kStAllyLeadWait);
            return 1;
        }
        if (player_in_way(d)) {
            d.set_state(kStAllyLeadPlayerInWay);
            return 1;
        }
        NodeRef reached;
        const auto status = RouteStatus(follow_ai_path(d, &reached));
        if (status == RouteStatus::Following || status == RouteStatus::Straight) {
            set_angle_to_dest(d);
            anim_call(d, 0, kRun);
            if (reached.valid()) {
                const auto& node = d.sys->nav()->paths()[reached.path].nodes[reached.node];
                for (int bit = 0; bit < 4; ++bit)
                    if (node.flags & (0x10000u << bit)) sp_of(d).speak_line(d, 0x44 + bit);
            }
        } else if (status == RouteStatus::Arrived) {
            d.set_state(kStAllyLeadDone);
        } else {
            anim_call(d, 0, kStandAlert);
        }
        return 1;
    }
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyLeadPlayerInWay 0x1e -------------------------------------------------------------------------------
int state_ally_lead_in_way(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kStandAlert);
        set_idle_timeout(d, 3, 2);
        return 1;
    case kMsgTimeout:
        d.set_state(kStAllyLead);
        return 1;
    case kMsgTick:
        if (!player_in_way(d)) d.set_state(kStAllyLead);
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyLeadHide 0x1f: take cover while Bond works ------------------------------------------------------------------
int state_ally_lead_hide(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kCrouch);
        d.timer1 = {};
        return 1;
    case kMsgTick:
        if (escort_threat_visible(d, 14.0f)) d.timer1 = {};
        else if (!d.timer1.at) d.timer1 = {d.now() + d.seconds(2.0f), 0};
        return 1;
    case kMsgTimer1:
        if (!escort_threat_visible(d, 14.0f)) d.set_state(kStAllyLeadWait);
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyLeadWait 0x20 / MissionWait 0x21 -------------------------------------------------------------------------------
int state_ally_lead_wait(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick:
        if (escort_threat_visible(d, 10.0f)) {
            stop(d);
            d.set_state(kStAllyLeadHide);
        } else if (player_dist(d) <= 12.0f) {
            d.set_state(kStAllyLead);
        }
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

int state_ally_lead_mission_wait(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        stand_idle_anim(d, false);
        set_idle_timeout(d, 10, 5);
        return 1;
    case kMsgTimeout:
        d.set_state(kStAllyLead);
        return 1;
    case kMsgTick:
        if (player_dist(d) <= 6.0f) d.set_state(kStAllyLead);
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyLeadBondCombat 0x22: fights while leading -------------------------------------------------------------------------
int state_ally_lead_combat(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        set_as_attacking(d);
        return 1;
    case kMsgTick:
        sp_of(d).note_attacker(d);
        if (!d.opponent.valid() || d.lost_frames > 30) {
            d.set_state(d.smi.prev == kStAllyFollow ? kStAllyFollow : kStAllyLead);
            return 1;
        }
        set_angle_to_obj(d, d.opponent, 0.0f);
        anim_call(d, 0, kAimStand);
        d.fire_requested = !d.fire_lock;
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyLeadDone 0x23 --------------------------------------------------------------------------------------------------------------
int state_ally_lead_done(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return lead_reaction(d, m);
    }
}

// ---- AllyFollowInit 0x24 / AllyFollow 0x25: stick to the player ----------------------------------------------------------------------------
int state_ally_follow_init(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(kStAllyFollow);
        return 1;
    }
    return skeleton(d, m);
}

int state_ally_follow(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        return 1;
    case kMsgTick: {
        const int next = enemy_look_for_opponent(d);
        if (next != 0 && (d.sight_flags & sight::kSeen)) {
            d.set_state(kStAllyLeadBondCombat);
            return 1;
        }
        if (player_dist(d) > 3.0f) {
            move_to_object(d, player_target(), 2.5f);
            set_angle_to_dest(d);
            anim_for_dist(d, d.mv.route_distance);
        } else {
            d.set_state(kStAllyFollowWait);
        }
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

// ---- AllyFollowWait 0x26 / FollowDone 0x27 -----------------------------------------------------------------------------------------------
int state_ally_follow_wait(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        stand_idle_anim(d, false);
        return 1;
    case kMsgTick:
        if (player_dist(d) > 3.0f) d.set_state(kStAllyFollow);
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_ally_follow_done(Drone& d, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) {
        stand_idle_anim(d, false);
        return 1;
    }
    return skeleton(d, m);
}

// ---- AllyGoToGoalPosition 0x28 --------------------------------------------------------------------------------------------------------------
int state_ally_goto_goal(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        return 1;
    case kMsgTick:
        walk_goal(d, kStAllyFollowWait, kRun);
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- Surrender_Anim 0x3f / Surrendered 0x40 / Unsurrender_Anim 0x41 ----------------------------------------------------------------------
// NDrone2_CheckSurrender sends eligible drones here on first sight.
int state_surrender_anim(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        if (d.opponent.valid()) set_angle_to_obj(d, d.opponent, 0.0f, true);
        talk(d, Speech::Surrender);
        anim_call(d, 0, kSurrender, 0, kStSurrendered);
        return 1;
    case kMsgTick:
        return 1;
    default:
        // Surrendering drones take no combat actions; only death/stun divert them.
        if (m.id == kMsgBullet || m.id == kMsgExplosive || m.id == kMsgPunch) {
            skel_impact(d, m, kStAttack);
            return 1;
        }
        return m.id == kMsgEnter || m.id == kMsgTick || m.id == kMsgNone ? 1 : 0;
    }
}

int state_surrendered(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kSurrendered);
        set_idle_timeout(d, 30, 30);
        return 1;
    case kMsgTimeout:
        d.set_state(kStUnsurrender_Anim);   // gave up waiting: back into the fight
        return 1;
    case kMsgTick:
        // Executed anyway while surrendered: mission failure path of the original.
        if (!d.alive()) return 1;
        return 1;
    default:
        if (m.id == kMsgBullet || m.id == kMsgExplosive || m.id == kMsgPunch) {
            skel_impact(d, m, kStAttack);
            return 1;
        }
        return 0;
    }
}

int state_unsurrender_anim(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kCStand, 0, kStAttack);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- KnockedOut_Anim 0x42 / Knocked_Out 0x43 (taser / punch KOs) ---------------------------------------------------------------------------
int state_knocked_out_anim(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kKnockOut, 0, kStKnocked_Out);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return 1;
}

int state_knocked_out(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kKnockOut);
        set_idle_timeout(d, 20, 10);
        return 1;
    case kMsgTimeout:
        d.set_state(kStUnsurrender_Anim);   // wakes back up like the original's recover path
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

}  // namespace

void register_ally_states() {
    using drone::register_state;
    register_state(kStAllyLeadInit, "AllyLeadInit", state_ally_lead_init);
    register_state(kStAllyLead, "AllyLead", state_ally_lead);
    register_state(kStAllyLeadPlayerInWay, "AllyLeadPlayerInWay", state_ally_lead_in_way);
    register_state(kStAllyLeadHide, "AllyLeadHide", state_ally_lead_hide);
    register_state(kStAllyLeadWait, "AllyLeadWait", state_ally_lead_wait);
    register_state(kStAllyLeadMissionWait, "AllyLeadMissionWait", state_ally_lead_mission_wait);
    register_state(kStAllyLeadBondCombat, "AllyLeadBondCombat", state_ally_lead_combat);
    register_state(kStAllyLeadDone, "AllyLeadDone", state_ally_lead_done);
    register_state(kStAllyFollowInit, "AllyFollowInit", state_ally_follow_init);
    register_state(kStAllyFollow, "AllyFollow", state_ally_follow);
    register_state(kStAllyFollowWait, "AllyFollowWait", state_ally_follow_wait);
    register_state(kStAllyFollowDone, "AllyFollowDone", state_ally_follow_done);
    register_state(kStAllyGoToGoalPosition, "AllyGoToGoalPosition", state_ally_goto_goal);
    register_state(kStSurrender_Anim, "Surrender_Anim", state_surrender_anim);
    register_state(kStSurrendered, "Surrendered", state_surrendered);
    register_state(kStUnsurrender_Anim, "Unsurrender_Anim", state_unsurrender_anim);
    register_state(kStKnockedOut_Anim, "KnockedOut_Anim", state_knocked_out_anim);
    register_state(kStKnocked_Out, "Knocked_Out", state_knocked_out);
}

}  // namespace nf::sp
