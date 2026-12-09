// Special states (docs/spec-arena-ai.md Part 3 §9/§10): death / fade, taser / stun /
// smoke reactions, impact states, abseil, the ninja boss, the astronaut boss, and the
// framework leftovers (DeleteMe, FailMission, JustStand, testers, doors, ActionAnim,
// seen-body reactions, ElevatorJumper).
#include "game/sp_civilian_util.hpp"
#include "game/drone_weap.hpp"
#include "game/sp_common.hpp"
#include "game/sp_idle.hpp"
#include "game/sp_states.hpp"

namespace nf::sp {

using namespace nf::drone;

namespace {

int skeleton(Drone& d, const Msg& m) { return skel_common(d, m, kStAttack) ? 1 : 0; }

// ---- DeathByExplosion 0x45 / SpecialDeath_Anim 0x46 -----------------------------------------------
int state_death_by_explosion(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        on_init_death(d);
        notify_death(d);
        anim_call(d, 0, kDeathExplosive, 0, kStDead);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

int state_special_death_anim(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        notify_death(d);
        talk(d, Speech::Death);
        anim_call(d, 0, kDeathDir, 0, kStDead);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

// ---- Dead 0x47 / Fade 0x48 / FadeFast 0x49 -------------------------------------------------------------------
int state_dead(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kDead);
        set_idle_timeout(d, 10, 5);   // corpse lingers, then fades
        return 1;
    case kMsgTimeout:
        d.set_state(kStFade);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

int state_fade(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        set_idle_timeout(d, 3, 0);
        return 1;
    case kMsgTick:
        d.fade -= 1.0f / 90.0f;   // ~3 s fade at 30 Hz
        if (d.fade <= 0) {
            d.fade = 0;
            d.set_state(kStDeleteMe);
        }
        return 1;
    case kMsgTimeout:
        d.set_state(kStDeleteMe);
        return 1;
    default:
        return 1;
    }
}

int state_fade_fast(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        set_idle_timeout(d, 1, 0);
        return 1;
    case kMsgTick:
        d.fade -= 1.0f / 30.0f;
        if (d.fade <= 0) {
            d.fade = 0;
            d.set_state(kStDeleteMe);
        }
        return 1;
    case kMsgTimeout:
        d.set_state(kStDeleteMe);
        return 1;
    default:
        return 1;
    }
}

// ---- Taser 0x4a / Stunned 0x4b / Stunned_Recover 0x4c ------------------------------------------------------------------
int state_taser(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, d.taser_hits > 2 ? kTaser2 : kTaser1, 0, kStStunned);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

int state_stunned(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kStunned1);
        set_idle_timeout(d, 4, 2);
        return 1;
    case kMsgTimeout:
        d.set_state(kStStunned_Recover);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

int state_stunned_recover(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kStunned2, 0, kStAttack);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- StunGrenade 0x4d..0x4f / StunDart 0x50..0x52 -------------------------------------------------------------------------------
// Impact -> loop (eyes covered) -> recover.
int state_stun_grenade_impact(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        anim_call(d, 0, kStunGrenade1, 0, kStStunGrenadeLoop);
        return 1;
    }
    return 1;
}

int state_stun_grenade_loop(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kStunGrenade2);
        set_idle_timeout(d, 5, 3);
        return 1;
    case kMsgTimeout:
        d.set_state(kStStunGrenadeRecover);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

int state_stun_grenade_recover(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kCStand, 0, kStAttack);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

int state_stun_dart_impact(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        stop(d);
        sx(d).running_to_alarm = false;
        alert_status_set(d, AlertStatus::Relaxed);
        // The dart interrupts the current gesture and its pending completion.
        d.anim.clip_running = d.anim.clip_end_event = false;
        d.anim.next_anim = d.anim.end_state = d.anim.end_msg = 0;
        const int fall = anim_can_do(d, kStunDart1) ? kStunDart1 : kStunDart2;
        if (anim_can_do(d, fall)) anim_call(d, 0, fall, 0, kStStunDartLoop);
        else d.set_state(kStStunDartLoop);
        return 1;
    }
    if (d.health <= 0.0f) d.set_state(kStateDeathAnim);
    return 1;
}

int state_stun_dart_loop(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter: {
        // DroneFunc_RecoverTime scales the K5's 60/120 seconds by the NPC's recovery stat.
        const float base = d.last_hit.weapon == 68 ? 120.0f : 60.0f;
        d.idle_timeout = d.now() + d.seconds(base * 0.01f * std::max(0, 200 - sx(d).cfg.stat_b9));
        return 1;
    }
    case kMsgTimeout:
        d.set_state(kStStunDartRecover);
        return 1;
    case kMsgTick:
        return 1;
    default:
        if (d.health <= 0.0f) d.set_state(kStateDeathAnim);
        return 1;
    }
}

int state_stun_dart_recover(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kStand, 0, d.side == kSideNeutral && d.smi.saved != 0 ? d.smi.saved : kStAttack);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

// ---- PunchImpact 0x53 / ExplosiveImpact 0x54 / BulletImpact 0x55 ------------------------------------------------------------------
// DroneFunc_HandleImpact targets: flinch clips, then back to the return state.
int state_punch_impact(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        talk(d, Speech::Pain);
        anim_call(d, 0, kPunched, 0, kStAttack);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_explosive_impact(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        if (d.health <= 0.0f)
            return explosive_impact(d, d.has_last_hit ? &d.last_hit : nullptr, 0, true);
        talk(d, Speech::Pain);
        anim_call(d, 0, kExplosive, 0, kStAttack);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_bullet_impact(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        if (!d.alive()) {   // killed by the burst: death anim handles the rest
            d.set_state(kStDeath_Anim);
            return 1;
        }
        talk(d, Speech::Pain);
        anim_call(d, 0, kImpact, 0, kStAttack);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- SmokedOut 0x7b..0x7d ----------------------------------------------------------------------------------------------------------------
int state_smoked_out(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        anim_call(d, 0, kSmoked, 0, kStSmokedOut_Loop);
        return 1;
    }
    return 1;
}

int state_smoked_out_loop(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kSmoked);
        set_idle_timeout(d, 5, 3);
        return 1;
    case kMsgTimeout:
        d.set_state(kStSmokedOut_Recover);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return 1;
    }
}

int state_smoked_out_recover(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kCStand, 0, kStAttack);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

// ---- SeenDeadBody 0x9e / SeenSurrenderedDrone 0x9f -------------------------------------------------------------------------
// Awareness pings: look at the body, then escalate to SearchArea.
int state_seen_dead_body(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        set_angle_to_obj(d, d.opponent, 0.0f, true);
        anim_call(d, 0, kStandAlertLook);
        set_idle_timeout(d, 3, 2);
        return 1;
    case kMsgTimeout:
        d.set_state(kStSearchArea);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_seen_surrendered(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kStandAlertLook);
        set_idle_timeout(d, 2, 2);
        return 1;
    case kMsgTimeout:
        d.set_state(d.initial_state);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- HoldItRightThere 0x80: armed standoff before the fight ------------------------------------------------------------------
int state_hold_it(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        if (d.opponent.valid()) set_angle_to_obj(d, d.opponent, 0.0f, true);
        anim_call(d, 0, kAimStand);
        talk(d, Speech::Other);
        set_idle_timeout(d, 3, 2);
        return 1;
    case kMsgTimeout:
        d.set_state(kStAttack);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- OpenDoor 0x81 / KickObject 0x82 / ActionAnim 0x83 ----------------------------------------------------------------------------
int state_open_door(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kCStand, 0, sx(d).return_state2 != 0 ? sx(d).return_state2 : kStPatrol);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_kick_object(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kKick, 0, kStPatrol);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_action_anim(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kIdleAnim, 0, sx(d).return_state2);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- ElevatorJumper 0x8d: rides the scripted lift, then resumes ----------------------------------------------------------------------
int state_elevator_jumper(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kStand);
        set_idle_timeout(d, 6, 0);
        return 1;
    case kMsgTimeout:
        d.set_state(d.initial_state);
        return 1;
    case kMsgTick:
        return 1;
    default:
        return skeleton(d, m);
    }
}

// ---- Abseil 0x8e..0x92 ----------------------------------------------------------------------------------------------------------------------------
constexpr float kAbseilSpeed = 6.9f;     // AbseilSlide 0x1697ac
constexpr float kAbseilCombatHeight = 3.0f;

void update_abseil_aim(Drone& d) {
    d.fire_requested = d.opponent.valid() && (d.sight_flags & sight::kSeen) != 0 && !d.fire_lock;
    const auto& notify_attack = d.sys->callbacks().seen_and_attacking;
    if (d.fire_requested && notify_attack) notify_attack(d);
    set_angle_to_obj(d, d.opponent, 0.0f, true);
}

int state_abseil_init(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.mv.disabled = true; // The rope supports the drone before descent starts.
        d.mv.fly = true;       // Allow yaw steering without horizontal thrust.
        d.mv.fly_speed = 0.0f;
        d.fly_velocity = d.fall_velocity = {};
        d.flags |= flag::kAware;
        anim_call(d, 0, kAbseilHang);
        d.timer1 = {d.now() + 1 + d.sys->rand_int(d.seconds(1.0f)), 0};
        return 1;
    case kMsgTimer1:
        d.set_state(kStAbseilSlide);
        return 1;
    case kMsgTick:
        set_angle_to_obj(d, d.opponent, 0.0f, true);
        return 1;
    default:
        return skel_impact(d, m, kStAbseilInit);
    }
}

int state_abseil_slide(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kAbseilSlide);
        return 1;
    case kMsgTick: {
        update_abseil_aim(d);
        if (d.dtype == 0x1b && d.on_ground) {
            d.set_state(kStAbseilStepOff);
            return 1;
        }
        if (d.dtype == 0x1c) {
            const float distance = d.opponent.valid()
                ? d.pos[1] - target_pos(*d.sys, d.opponent)[1] - kAbseilCombatHeight : 0.0f;
            if (distance <= 0.01f) d.set_state(kStAbseilHang);
            else d.fly_velocity[1] = -std::min(kAbseilSpeed, distance * d.rate());
        } else {
            d.fly_velocity[1] = -kAbseilSpeed;
        }
        return 1;
    }
    default:
        return skel_impact(d, m, kStAbseilSlide);
    }
}

int state_abseil_hang(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        anim_call(d, 0, kAbseilHang);
        d.fly_velocity = {};
        return 1;
    case kMsgTick:
        update_abseil_aim(d);
        if (d.opponent.valid() && d.pos[1] - target_pos(*d.sys, d.opponent)[1] > kAbseilCombatHeight + 0.15f)
            d.set_state(kStAbseilSlide);
        return 1;
    default:
        return skel_impact(d, m, kStAbseilHang);
    }
}

int state_abseil_step_off(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        d.mv.disabled = d.mv.fly = d.fire_requested = false;
        d.fly_velocity = {};
        d.dtype = d.dtype_base;
        anim_call(d, 0, kStandAlert, 0, kStAttack);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

int state_abseil_death(Drone& d, const Msg& m) {
    if (m.id != kMsgEnter) return 1;
    d.mv.disabled = d.mv.fly = d.fire_requested = false;
    d.fly_velocity = {};
    d.timer1 = {};
    d.ghost = true;
    on_init_death(d);
    notify_death(d);
    anim_call(d, 0, kDeath, 0, kStDead);
    return 1;
}

// ---- Ninja 0xa6..0xb3 (DTYPE 0xd boss) -------------------------------------------------------------------------------------------------
// Melee boss: closes range with flips, sword at short range, gun at long range.
int state_ninja_stand(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        d.ninja_sword_drawn = false;
        anim_call(d, 0, kzNinjaStand);
        return 1;
    case kMsgTick: {
        if (!d.opponent.valid()) return 1;
        if (d.opp_dist > 15.0f) d.set_state(kStNinjaAttackLongRange);
        else if (d.opp_dist > 2.0f) d.set_state(kStNinjaGetCloseToPlayer);
        else d.set_state(kStNinjaAttackShortRange);
        return 1;
    }
    default:
        return skeleton(d, m);
    }
}

int state_ninja_attack(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(kStNinjaStand);
        return 1;
    }
    return skeleton(d, m);
}

int ninja_close(Drone& d, int arrived_state, int move_dasc) {
    if (!d.opponent.valid()) {
        d.set_state(kStNinjaStand);
        return 1;
    }
    if (d.opp_dist <= 2.0f) {
        d.set_state(arrived_state);
        return 1;
    }
    // Route arrival is measured in the ground plane. Leave room for the
    // difference in height so the full 3-D strike distance can reach 2 m.
    const auto status = RouteStatus(move_to_object(d, d.opponent, 1.6f));
    if (status == RouteStatus::Following || status == RouteStatus::Approximate || status == RouteStatus::Straight) {
        set_angle_to_dest(d);
        anim_call(d, 0, move_dasc);
    } else {
        d.set_state(kStNinjaNoRoute);
    }
    return 1;
}

int state_ninja_long_range(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kzNinjaAimStand);
        return 1;
    }
    if (m.id == kMsgTick) {
        if (d.opp_dist <= 15.0f) {
            d.set_state(kStNinjaGetCloseToPlayer);
            return 1;
        }
        d.set_state(kStNinjaStandFire);
        return 1;
    }
    return skeleton(d, m);
}

int state_ninja_mid_range(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) return ninja_close(d, kStNinjaSword, kzNinjaRun);
    return skeleton(d, m);
}

int state_ninja_short_range(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        if (!d.opponent.valid()) {
            d.set_state(kStNinjaStand);
            return 1;
        }
        set_angle_to_obj(d, d.opponent, 0.0f, true);
        d.set_state(kStNinjaSword);
        return 1;
    }
    return skeleton(d, m);
}

int state_ninja_get_close(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) d.flags |= flag::kAware;
    if (m.id == kMsgEnter || m.id == kMsgTick) return ninja_close(d, kStNinjaSword, kzNinjaStealthRun);
    return skeleton(d, m);
}

int state_ninja_sword(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        if (!d.opponent.valid() || d.opp_dist <= 0.0f || d.opp_dist > 2.0f) {
            d.set_state(kStNinjaStand);
            return 1;
        }
        set_angle_to_obj(d, d.opponent, 0.0f, true);
        anim_call(d, 0, kzNinjaSwordAttack, 0, kStNinjaStand);
        return 1;
    case kMsgTick:
        set_angle_to_obj(d, d.opponent, 0.0f);
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_ninja_somersault(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kzNinjaSomersault, 0, kStNinjaStand);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

int state_ninja_backflip(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kzNinjaBackflip, 0, kStNinjaStand);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

int state_ninja_sideflip(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        d.set_state(d.sys->rand_int(2) ? kStNinjaSideflipLeft : kStNinjaSideflipRight);
        return 1;
    }
    return skeleton(d, m);
}

int state_ninja_sideflip_left(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kzNinjaFlipLeft, 0, kStNinjaStand);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

int state_ninja_sideflip_right(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kzNinjaFlipRight, 0, kStNinjaStand);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return skeleton(d, m);
}

int state_ninja_stand_fire(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.flags |= flag::kAware;
        set_angle_to_obj(d, d.opponent, 0.0f, true);
        anim_call(d, 0, kzNinjaAimStand);
        return 1;
    case kMsgAnimResume:
        d.set_state(kStNinjaStand);
        return 1;
    case kMsgTick:
        set_angle_to_obj(d, d.opponent, 0.0f);
        d.fire_requested = !d.fire_lock;
        return 1;
    default:
        return skeleton(d, m);
    }
}

int state_ninja_no_route(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter || m.id == kMsgTick) {
        const int evade = evasive_move(d);
        d.set_state(evade != 0 ? evade : kStNinjaStand);
        return 1;
    }
    return skeleton(d, m);
}

// ---- Astronaut 0xbd..0xc2 (space boss, flight movement) ----------------------------------------------------------------------------
constexpr std::uint32_t kDrakeSpacesuit = 0x050000ba;

struct DrakeFlight : SlotBase {
    std::vector<Vec3> exit_route;
    std::size_t next_point = 0;
};

// DroneMove_AstronautCombat (0x154618), for every astronaut but Drake. The body faces the opponent
// and fires while it is seen. When the pause after the last pick has run out, a point 10 to 20 from
// the opponent in a random direction is tried: if it lies in an AI box of kind 3 it becomes the
// flight destination, the next pause is 2 to 7 seconds and the drone goes to CombatMove. Otherwise,
// once within 3 of the destination, it goes back to Combat (thrust off; it keeps drifting).
struct AstronautMove : SlotBase {
    std::int64_t picked = 0, pause = 0;  // Drone+3288, +3292
};

void astronaut_combat_move(Drone& d) {
    if (!d.opponent.valid()) return;
    // [INFERENCE: the original leaves the facing alone under three conditions on words that were
    // not identified (+1268 bit 0x08000000, the opponent's +1844 bit 2, +1392 bits 0x380).]
    const Vec3 to_opponent = d.opp_pos - d.pos;
    d.mv.dest_angle = std::atan2(to_opponent[0], to_opponent[2]);
    d.fire_requested = (d.sight_flags & sight::kSeen) != 0 && !d.fire_lock;
    auto& move = sx(d).slot<AstronautMove>();
    if (move.picked + move.pause < d.now()) {
        Vec3 offset{d.sys->frand(2.0f) - 1.0f, d.sys->frand(2.0f) - 1.0f, d.sys->frand(2.0f) - 1.0f};
        offset = normalised(offset) * (d.sys->frand(10.0f) + 10.0f);
        const Vec3 point = d.opp_pos + offset;
        if (!sp_of(d).level().in_volume(point, 3)) return;
        d.mv.fly = true;
        d.mv.dest = point;
        move.picked = d.now();
        move.pause = d.seconds(2.0f) + std::int64_t(d.sys->rand_int(std::uint32_t(d.seconds(5.0f))));
        d.set_state(kStAstronautCombatMove);
    } else if (length(d.mv.dest - d.pos) < 3.0f) {
        d.set_state(kStAstronautCombat);
    }
}

void astronaut_move_anim(Drone& d) {
    // DroneMove_AstronautAnim (0x155ea0): the thruster pose by where the destination lies off the nose.
    const Vec3 delta = d.mv.dest - d.pos;
    const float off = angle_diff(d.yaw, std::atan2(delta[0], delta[2]));
    const float size = std::fabs(off);
    anim_call(d, 0, size < 0.7853982f ? kAstro_MoveForward : size > 2.3561945f ? kAstro_MoveBack :
                    off > 0.0f ? kAstro_MoveLeft : kAstro_MoveRight);
}

int state_astronaut_launch(Drone& d, const Msg& m) {
    // NDrone2_DSTATE_AstronautLaunch (0x16dd28) is one routine for every astronaut: flight on, the
    // mission path assigned, thrust 6.9 along it (NDrone2_UpdateMissionRoute), then CombatMove; with
    // no path, CombatMove at once. [INFERENCE: the port has no flying mission-route follower, so
    // the waypoints are flown at a steady 6.9 as was already done for Drake.] Drake keeps the
    // port's own combat state at the end of his path.
    {
        const bool drake = d.skin_hash == kDrakeSpacesuit;
        auto& flight = sx(d).slot<DrakeFlight>();
        if (m.id == kMsgEnter) {
            flight = DrakeFlight{};
            d.mv.disabled = true;  // use the flight integrator and skip gravity
            d.flags |= flag::kAware | flag::kAlertableByDroneSight;
            if (!drake) sx(d).slot<AstronautMove>() = AstronautMove{};
            if (assign_ai_path(d, pathflag::kMission)) {
                const auto& route = d.nav->mission_route();
                const auto& path = d.sys->nav()->paths()[std::size_t(route.path)];
                for (const auto node : route.nodes) flight.exit_route.push_back(path.nodes[node].pos);
            } else if (!drake) {
                d.set_state(kStAstronautCombatMove);
                return 1;
            }
            anim_call(d, 0, kAstro_MoveForward);
            return 1;
        }
        if (m.id == kMsgTick) {
            // Follow the authored waypoints in three dimensions.
            if (flight.next_point < flight.exit_route.size() &&
                length(flight.exit_route[flight.next_point] - d.nav_pos()) < .4f)
                ++flight.next_point;
            if (flight.next_point == flight.exit_route.size()) {
                d.fly_velocity = {};
                d.set_state(drake ? kStAstronautCombat : kStAstronautCombatMove);
            } else {
                const Vec3 delta = flight.exit_route[flight.next_point] - d.nav_pos();
                const float dist = length(delta);
                d.fly_velocity = delta * (std::min(6.9f, dist * d.rate()) / dist);
                snap_yaw(d, std::atan2(delta[0], delta[2]));
            }
            return 1;
        }
        if (m.id == kMsgNone) return 1;
        return skel_impact(d, m, 0);
    }
}

int state_astronaut_hit(Drone& d, const Msg& m) {
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        anim_call(d, 0, kImpact, 0, kStAstronautCombat);
        return 1;
    }
    if (m.id == kMsgTick) return 1;
    return 1;
}

int state_astronaut_death(Drone& d, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) {
        if (m.id == kMsgEnter) notify_death(d);
        anim_call(d, 0, kAstro_Death1, 0, kStDead);
        return 1;
    }
    return 1;
}

int state_astronaut_combat(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        // NDrone2_DSTATE_AstronautCombat (0x174458): thrust and steering off, hover pose.
        anim_call(d, 0, kAstro_Hover);
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        if (d.skin_hash != kDrakeSpacesuit) {
            d.mv.disabled = true;
            d.mv.fly = false;
            d.mv.fly_speed = 0.0f;
        }
        return 1;
    case kMsgTick:
        if (d.skin_hash == kDrakeSpacesuit) {
            const auto* bond = d.sys->world().player(0);
            if (!bond || !bond->alive() || !bond->enabled()) return 1;
            d.opponent = TargetRef::player(0);
            d.opp_pos = bond->eye();
            const Vec3 delta = d.opp_pos - d.pos;
            const float distance = length(delta);
            snap_yaw(d, std::atan2(delta[0], delta[2]));
            const bool approach = distance > 15.0f;
            const bool retreat = distance < 9.0f;
            d.fly_velocity = normalised(delta) * (approach ? 3.6f : retreat ? -3.6f : 0.0f);
            anim_call(d, 0, approach ? kAstro_MoveForward : retreat ? kAstro_MoveBack : kAstro_Hover);
            if (!d.fire_lock && d.now() >= d.last_shot_time + d.seconds(2.5f) &&
                d.sys->collision().line_of_sight(d.pos, d.opp_pos, pick::kIgnoreGhost))
                weap::fire_weapon(d);
            return 1;
        }
        if (const auto& notify = d.sys->callbacks().seen_and_attacking; notify && d.fire_requested) notify(d);
        if (d.opponent.valid()) astronaut_combat_move(d);
        return 1;
    default:
        if (d.skin_hash == kDrakeSpacesuit) return skel_impact(d, m, 0);
        return skeleton(d, m);
    }
}

int state_astronaut_combat_move(Drone& d, const Msg& m) {
    // NDrone2_DSTATE_AstronautCombatMove (0x174550): thrust 2 toward the picked point, for at most
    // five seconds (timer 1), then Combat.
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        d.mv.disabled = true;
        d.mv.fly_speed = 2.0f;
        d.flags |= flag::kAware | flag::kAlertableByDroneSight;
        d.timer1 = {d.now() + d.seconds(5.0f), 0};
        return 1;
    case kMsgTick:
        if (const auto& notify = d.sys->callbacks().seen_and_attacking; notify && d.fire_requested) notify(d);
        if (!d.opponent.valid()) {
            d.set_state(kStAstronautCombat);
            return 1;
        }
        astronaut_combat_move(d);
        if (d.state() == kStAstronautCombatMove) astronaut_move_anim(d);
        return 1;
    case kMsgTimer1:
        d.set_state(kStAstronautCombat);
        return 1;
    default:
        return skel_impact(d, m, kStAstronautHit);
    }
}

int state_space_drake(Drone& d, const Msg& m) {
    if (m.id == kMsgEnter) {
        d.ghost = true;  // This standing actor is replaced when the shuttle cue releases the boss.
        stand_idle_anim(d, false);
        return 1;
    }
    if (m.id == kMsgTick) {
        if (sp_of(d).channels.on(10)) d.set_state(kStDeleteMe);
        else stand_idle_anim(d, true);
        return 1;
    }
    return m.id == kMsgNone;
}

// ---- framework leftovers: DeleteMe / FailMission / JustStand / testers / HangUp / WaitForever ----
int state_delete_me(Drone& d, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) {
        d.pending_delete = true;   // Drone_Delete at the end of the tick
        return 1;
    }
    return 1;
}

int state_fail_mission(Drone& d, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) {
        mission_fail(d, 0x1, 0x4000034);
        d.set_state(kStWaitForever);
        return 1;
    }
    return 1;
}

int state_just_stand(Drone& d, const Msg& m) {
    switch (m.id) {
    case kMsgNone:
        return 1;
    case kMsgEnter:
        anim_call(d, 0, kStand);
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

int state_tester(Drone& d, const Msg& m, int next) {
    // Tester1..4 walk the mission route and chain into each other (animation test path).
    if (m.id == kMsgNone) return 1;
    if (m.id == kMsgEnter) {
        refind_mission_path(d);
        return 1;
    }
    if (m.id == kMsgTick) {
        const int status = move_to_ai_goal(d);
        if (status == int(RouteStatus::Following)) anim_call(d, 0, kWalk);
        else d.set_state(next);
        return 1;
    }
    return skeleton(d, m);
}
int state_tester1(Drone& d, const Msg& m) { return state_tester(d, m, kStTester2); }
int state_tester2(Drone& d, const Msg& m) { return state_tester(d, m, kStTester3); }
int state_tester3(Drone& d, const Msg& m) { return state_tester(d, m, kStTester4); }
int state_tester4(Drone& d, const Msg& m) { return state_tester(d, m, kStTester1); }

int state_hang_up(Drone& d, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) {
        anim_call(d, 0, kAbseilHang);
        return 1;
    }
    return 1;
}

int state_wait_forever(Drone&, const Msg& m) {
    if (m.id == kMsgNone || m.id == kMsgEnter || m.id == kMsgTick) return 1;
    return 0;
}

}  // namespace

void register_special_states() {
    using drone::register_state;
    register_state(kStDeathByExplosion, "DeathByExplosion", state_death_by_explosion);
    register_state(kStSpecialDeath_Anim, "SpecialDeath_Anim", state_special_death_anim);
    register_state(kStDead, "Dead", state_dead);
    register_state(kStFade, "Fade", state_fade);
    register_state(kStFadeFast, "FadeFast", state_fade_fast);
    register_state(kStTaser, "Taser", state_taser);
    register_state(kStStunned, "Stunned", state_stunned);
    register_state(kStStunned_Recover, "Stunned_Recover", state_stunned_recover);
    register_state(kStStunGrenadeImpact, "StunGrenadeImpact", state_stun_grenade_impact);
    register_state(kStStunGrenadeLoop, "StunGrenadeLoop", state_stun_grenade_loop);
    register_state(kStStunGrenadeRecover, "StunGrenadeRecover", state_stun_grenade_recover);
    register_state(kStStunDartImpact, "StunDartImpact", state_stun_dart_impact);
    register_state(kStStunDartLoop, "StunDartLoop", state_stun_dart_loop);
    register_state(kStStunDartRecover, "StunDartRecover", state_stun_dart_recover);
    register_state(kStPunchImpact, "PunchImpact", state_punch_impact);
    register_state(kStExplosiveImpact, "ExplosiveImpact", state_explosive_impact);
    register_state(kStBulletImpact, "BulletImpact", state_bullet_impact);
    register_state(kStSmokedOut, "SmokedOut", state_smoked_out);
    register_state(kStSmokedOut_Loop, "SmokedOut_Loop", state_smoked_out_loop);
    register_state(kStSmokedOut_Recover, "SmokedOut_Recover", state_smoked_out_recover);
    register_state(kStSeenDeadBody, "SeenDeadBody", state_seen_dead_body);
    register_state(kStSeenSurrenderedDrone, "SeenSurrenderedDrone", state_seen_surrendered);
    register_state(kStHoldItRightThere, "HoldItRightThere", state_hold_it);
    register_state(kStOpenDoor, "OpenDoor", state_open_door);
    register_state(kStKickObject, "KickObject", state_kick_object);
    register_state(kStActionAnim, "ActionAnim", state_action_anim);
    register_state(kStElevatorJumper, "ElevatorJumper", state_elevator_jumper);
    register_state(kStAbseilInit, "AbseilInit", state_abseil_init);
    register_state(kStAbseilSlide, "AbseilSlide", state_abseil_slide);
    register_state(kStAbseilHang, "AbseilHang", state_abseil_hang);
    register_state(kStAbseilStepOff, "AbseilStepOff", state_abseil_step_off);
    register_state(kStAbseilDeath, "AbseilDeath", state_abseil_death);
    register_state(kStNinjaStand, "NinjaStand", state_ninja_stand);
    register_state(kStNinjaAttack, "NinjaAttack", state_ninja_attack);
    register_state(kStNinjaAttackLongRange, "NinjaAttackLongRange", state_ninja_long_range);
    register_state(kStNinjaAttackMidRange, "NinjaAttackMidRange", state_ninja_mid_range);
    register_state(kStNinjaAttackShortRange, "NinjaAttackShortRange", state_ninja_short_range);
    register_state(kStNinjaGetCloseToPlayer, "NinjaGetCloseToPlayer", state_ninja_get_close);
    register_state(kStNinjaSword, "NinjaSword", state_ninja_sword);
    register_state(kStNinjaSomersault, "NinjaSomersault", state_ninja_somersault);
    register_state(kStNinjaBackflip, "NinjaBackflip", state_ninja_backflip);
    register_state(kStNinjaSideflip, "NinjaSideflip", state_ninja_sideflip);
    register_state(kStNinjaSideflipLeft, "NinjaSideflipLeft", state_ninja_sideflip_left);
    register_state(kStNinjaSideflipRight, "NinjaSideflipRight", state_ninja_sideflip_right);
    register_state(kStNinjaStandFire, "NinjaStandFire", state_ninja_stand_fire);
    register_state(kStNinjaNoRoute, "NinjaNoRoute", state_ninja_no_route);
    register_state(kStAstronautLaunch, "AstronautLaunch", state_astronaut_launch);
    register_state(kStAstronautHit, "AstronautHit", state_astronaut_hit);
    register_state(kStAstronautDeath, "AstronautDeath", state_astronaut_death);
    register_state(kStAstronautCombat, "AstronautCombat", state_astronaut_combat);
    register_state(kStAstronautCombatMove, "AstronautCombatMove", state_astronaut_combat_move);
    register_state(kStSpaceDrake, "SpaceDrake", state_space_drake);
    register_state(kStDeleteMe, "DeleteMe", state_delete_me);
    register_state(kStFailMission, "FailMission", state_fail_mission);
    register_state(kStJustStand, "JustStand", state_just_stand);
    register_state(kStTester1, "Tester1", state_tester1);
    register_state(kStTester2, "Tester2", state_tester2);
    register_state(kStTester3, "Tester3", state_tester3);
    register_state(kStTester4, "Tester4", state_tester4);
    register_state(kStHangUp, "HangUp", state_hang_up);
    register_state(kStWaitForever, "WaitForever", state_wait_forever);
}

}  // namespace nf::sp
