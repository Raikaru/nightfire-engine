#pragma once

// DroneWeap_*: burst cadence, aiming and hit chance, firing through WeaponSystem, and NDrone2_HitDamage.
// Spec: docs/spec-arena-ai.md Part 3 §6.3-6.5 and Part 2A §4.

#include "game/drone.hpp"

namespace nf {
struct WeaponDef;
}

namespace nf::drone::weap {

// The states call `do_firing` (DroneWeap_DoFiring) while they want to shoot, exactly like the original states do;
// the core calls `handle_firing` (DroneWeap_HandleFiring) once per tick after movement.
// Returns false when the burst is finished (the original's 0 -> "burst done" flag).
bool do_firing(Drone& d);
void handle_firing(Drone& d);
// DroneWeap_Fire(new_burst): request continuous firing (fire_requested = 1, burst_done = 0, one_shot = 0); arms a new burst
// first unless one is already requested (SP).
void fire(Drone& d, bool new_burst = true);

// DroneWeap_NextBulletTime(dcv, new_burst, bot_flag): arms Drone::burst_left / next_bullet_time.
void next_bullet_time(Drone& d, bool new_burst, bool bot = false);
// DroneWeap_BurstDelay: pause between bursts in ticks (tuning DroneFiring_BurstDelay_*).
std::uint32_t burst_delay(const Drone& d);
// DroneWeap_Ready2Fire: target alive, weapon raised, aim within 20 degrees (30 for ninjas).
bool ready2fire(Drone& d);
// DroneWeap_DoOpponentTargetting: moving / stopped tracking of the target for the hit-chance model.
void opponent_targetting(Drone& d);
// DroneWeap_DoBulletAccuracy: rolls hit/miss (fills Drone::aim_offset). Returns true when the shot is a hit.
bool do_bullet_accuracy(Drone& d);
// Same with the Rand_FRand(100) draw injected (differential testing against the original, whose RNG is
// scripted by the harness; production calls the overload above).
bool do_bullet_accuracy(Drone& d, float rand_draw);
// DroneWeap_FireWeapon: one shot (or one burst pellet set) through the weapons system.
void fire_weapon(Drone& d);
void ninja_sword_impact(Drone& d);
struct HeldWeapon {
    std::uint32_t model_hash;
    Mat4 transform;  // character object space
};
// Third-person mesh and animated grip for the drone's current equipment.
std::optional<HeldWeapon> held_weapon(const Drone& d);
// The same pose for a given weapon row, whether or not the drone still holds it.
std::optional<HeldWeapon> weapon_pose(const Drone& d, const WeaponDef& weapon);
// The same for any animated character (AnimDatumGetWeaponInfo reads only the weapon row): script actors use it.
std::optional<HeldWeapon> weapon_pose(const CharacterInstance& character, const CharacterBank& bank,
                                      const WeaponDef& weapon);
// Where bullets leave the drone (weapon datum, else the right hand height on the torso).
Vec3 muzzle_position(const Drone& d);
// DroneWeap_DropWeapon: selected weapon bone transformed to world space, or obj+0x30 if ray-blocked.
Vec3 drop_position(const Drone& d, std::uint8_t bone);
// World matrix the dropped pickup starts from (Pickup_CreateSimple takes the gun matrix): the held weapon's
// pose when the skin has a grip for it, placed at drop_position.
Mat4 drop_transform(const Drone& d, const WeaponDef& weapon);
int drop_rounds(const WeaponDef& weapon);
// Drone_ModBulletDamage: multiplier on the damage of this drone's bullets.
float bullet_damage_scale(const Drone& d);
// DroneWeap_DropWeapon on death: content-layer hook only (DroneCallbacks::on_drop_weapon).

// BOT_getAggressionMul: firing-cadence factor from Drone::aggression (0.3 .. 1.0; x up to 3 at point-blank in MP).
float aggression_mul(const Drone& d);
// The weapon-raised anim flag (collbody+0xC8 & 0x1000).
bool weapon_raised(const Drone& d);

// Difficulty index into the three-entry tuning arrays: 1 easy, 2 normal, 3/4 hard, else normal.
int difficulty_index(int difficulty);
// PS2Sinf replica (range reduction + polynomial, .sdata constants @0x2f3b20): max 2.4e-7 vs the
// original over 2001 samples. Aim-wobble paths must use this, not host sinf.
float ps2_sin(float x);

}  // namespace nf::drone::weap
