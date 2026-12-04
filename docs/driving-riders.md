# Riders of enemy vehicles in DRIVING.ELF (Alpine Escape, MIS3)

Read-only research. "Read" = taken directly from the disassembly or data. "Inferred" = my interpretation.
Names come from DRIVING.SYM (a different build; used only for method names, matched to the shipped ELF by
vtable slot and by function order inside each translation unit).

Tools written (all in a scratch folder that is not kept): `riders.cpp` (rider records of
every vehicle AIEl), `aico.cpp` (AICo command records), `atr.cpp` (print any file of MIS3.VIV), `emu.py`
(replays the weapon table's static initialiser), `elf.py`, `d.py`, `funcs.py`, `vt.py`.

## 0. Short answers

- A vehicle AIEl carries up to (at least) two 32-byte rider records at +0x80 and +0xA0; the count is +0x7C.
  The record is the same structure the foot soldier has at AIEl +0x58 (`CARP::AIHenchInfo`).
- Single-seat sled (`small_snowmobile`): one rider of type 14 = `AICharacterEnemySnow`. He drives and shoots
  a hand weapon himself. Health 150/155 from his record.
- Two-seat sled (`supersnow`): two riders of class `AICharacterEnemySSnow`: type 16 = driver (seat 0, health
  1000/1200), type 15 = rear gunner (seat 1, health 150/200/350). Neither of them fires. The sled's gun is
  fired by the vehicle AI (`AIGroundVehicle::TurnTurret` / `FireBullets`); the gunner only poses to the turret
  angle and, when he dies, switches the vehicle's weapons off.
- The player's shot is a hitscan ray. Riders are tested as upright capsules (radius 0.35, height 2.0), the
  sled as sphere then box. A ray that goes through a sled and a rider's capsule hurts the rider, not the sled.
- Player's snowmobile gun: 30 a hit as coded (the table's own "Snowmobile gun" row says 50 but the fire code
  for that weapon type reads the "Ultralight gun" row). Head zone x6.
- Hit reaction is a random pick of canned hurt animations blended in over 0.25, not directional and not
  procedural. The single-seat rider is thrown off the sled when killed.

## 1. Rider records and creation

`AIElementController::WakeUp(CARP::AIElement&)` = 0x12cb08 (ends 0x12da20). Read.

Vehicle branch (AIEl +0x44 == 1), after the car is spawned (0x1ff850) and its health pointer set to
AIEl +0x4C (0x195a08):

```
n = AIEl[+0x7C]                               // rider count (0x12d2d0)
for i in 0..n-1:
    r = AIEl + 0x80 + i*0x20                  // rider record
    if r.health(+0x14, float) <= 0: continue  // 0x12d2f8
    M = identity; M.translation = vehicle attribute <seat marker>   // 0x169e48(vehicle+92, name)
    switch r.type (+0x00), jump table 0x36b200 for types 3..17:
        3  -> AICharacterEnemyWindow   ctor 0x1224b0, marker AIC_EWIND_POS, 368 bytes
        4  -> AICharacterEnemySunroof  ctor 0x120b70, marker AIC_ESUNR_POS, 384 bytes
        14 -> AICharacterEnemySnow     ctor 0x11e490(this, M, r.weapon, vehicle), marker AIC_ESNOW_POS, 384 bytes
        15 -> AICharacterEnemySSnow    ctor 0x11ff18(this, M, seat=1, vehicle), marker AIC_EVGUN_POS (0x36b1a8), 352 bytes
        16 -> AICharacterEnemySSnow    ctor 0x11ff18(this, M, seat=0, vehicle), marker AIC_EVDRI_POS (0x36b1b8), 352 bytes
        17 -> ctor 0x11aca8, marker AIC_BOND_POS (class AICharacterEnemyDriver, inferred)
        5..13 -> nothing
    actor = 0x10b298(model = table 0x327ba8[r.model], weapon = table 0x327b90[r.weapon], ...)
           // types 15/16/17 pass no weapon (a3 = 0)
    AIEl[+0xE0 + i*4] = character
    range class r[+0x1C]: 2 or 4 -> char.rangeSq(+100) *= 4 ; 3 or 5 -> *= 9
    human = Simulation::SpawnHumanObject(0x1ffb90)(type 0, pos AIEl+0x20/+0x30) ; AIEl[+0xEC + i*4] = human
    char.healthPtr(+104) = &r.health ; char.maxHealth(+112) = r.health
    Human::SetAICharacter(0x17f5a0) ; human.owner(+88) = vehicle (0x195c30) ; human.insideVehicle(+140) = 1
    actor weapon henchInfo (+348) = r                 // ActWeapon::SetHenchInfo
    if AIEl flags(+0x40) & 0x40: char.scoreable(+176) = 0
```

Rider record (32 bytes), read from the code above plus the foot-soldier path (which passes AIEl +0x58 as the
same pointer):

| off | field | notes |
|---|---|---|
| +0x00 | type | 3 window, 4 sunroof, 14 Snow, 15 SSnow gunner, 16 SSnow driver, 17 driver |
| +0x04 | model index | table 0x327ba8: 21 `2.h_snow.h_snow.t_snow.100`, 22 `2.h_snowt.h_snowt.t_snow.100`, 23 `2.h_snowt.h_snowt1.t_snow.100` |
| +0x08 | weapon index | table 0x327b90: 1 `ssmg`, 2 `bazooka`, 0/3/4 none |
| +0x0C | damage modifier, percent signed | = soldier AIEl +0x64 |
| +0x10 | accuracy, percent | = soldier AIEl +0x68 |
| +0x14 | health, float | rider's own health; soldiers use AIEl +0x4C instead |
| +0x18 | 0x1e in every record | not traced |
| +0x1C | range class | as above |

So the "seven words from +0x74" in the earlier notes are: +0x74 (low byte = spawn variant passed to the car
spawn; byte +0x77 selects a different spawn path, set for `openheli`), +0x78, +0x7C rider count, then the
first rider's type / model / weapon / damage modifier. The "+0x90" word printed earlier as "hp" is rider 0's
accuracy.

MIS3 data (tool `riders`), every armed sled:

| AIEl | model | sled health +0x4C | riders |
|---|---|---|---|
| 0 | small_snowmobile | 800 | type 14, ssmg, acc 20, health 155 |
| 1 | small_snowmobile | 400 | type 14, weapon 4 (none), acc 0, health 10000, range class 2 (the head-on rider) |
| 22 | small_snowmobile | 800 | type 14, ssmg, acc 40, health 155 |
| 26 | small_snowmobile | 650 | type 14, ssmg, acc 60, health 155 |
| 46 | small_snowmobile | 800 | type 14, ssmg, acc 30, health 150 |
| 2 | supersnow | 800 | gunner(15) model 22 health 350; driver(16) health 1200 |
| 25 | supersnow | 800 | gunner model 23 health 200; driver 1200 |
| 36 | supersnow | 1000 | gunner 150; driver 1000 |
| 47 | supersnow | 800 | driver 1200; gunner 350 |
| 55, 57, 58, 59 | supersnow | 800 | driver 1200; gunner 150 |

All rider damage modifiers are 0, all supersnow rider accuracies are 0 (unused, they do not shoot).
Sleds 19, 20, 40 (`small_snowmobile`, health 5000, flag 0x40) have no riders: props.

Vehicle attributes (`data\sim\attrib\pvehicle\*.atr` in MIS3.VIV):
- small_snowmobile: `AIC_ESNOW_POS = (0, 0.397, -0.8)`, `HAS_MACHINEGUNS=1`, `IS_SNOWMOBILE=1`.
- supersnow: `AIC_EVGUN_POS = (0, 0.37, -1.31)`, `AIC_EVDRI_POS = (0, -0.292, -0.367)`, `AIC_BOND_POS = (0, 0.31, -1.18)`,
  `AIC_PASS_POS = (0, -0.327, -0.467)`, `HAS_ROCKETS=1`, `HAS_MACHINEGUNS=1`, `HAS_TURRET=1`, `IS_SNOWMOBILE=1`,
  `BULLET_STREAK_TYPE=2`. No `AI_GOODAIM`.

### Classes

Vtables (8-byte {offset, fn} entries; slot 8+N is the state-N handler):
- `AICharacterEnemySnow` 0x368950, `AICharacterEnemySSnow` 0x368c18, `AICharacterEnemyGround` 0x368648.
- State numbers (from `this+76` and the slot each value dispatches to): 0 Initial, 1 Neutral, 2 Idling,
  8 Arming, 9 Armed, 10 Aiming, 11 Firing, 12 Reloading, 13 Unarming, 14 Hurting, 15 Dying, 16 Tilting,
  20 Running, 21 Leaning, 22 Dead.
- Other slots: 5 `NotifyZoneDamage`, 6 `GetZoneHitPointScale`, 7 `PlayZoneInjuryAnim`, 31 `HandleInterrupts`,
  33 `UpdateRotPos`, 34 `TargetIsInRange`, 36 `TargetIsAcquired`.

AICharacter fields used here (base ctor 0x118720): +0..63 matrix, +48 position, +64 collision bias (default
(-0.08, 0, 0.12)), +76 state, +84 current anim, +88 class-specific (Snow: weapon index; SSnow: seat),
+100 range squared (default 5625 = 75 units), +104 health pointer, +120 anim bank, +124/+128 15 (shots
counter), +140 fire interval 60 ticks, +144 next fire tick, +152 actor, +160 blend handle, +164 injury
zones, +168 last zone, +172 fire flag, +176 scoreable, +336 vehicle (Snow/SSnow).

## 2. Being shot

### 2a. The player's shot

`EFireWeapon::~EFireWeapon` = 0x14ca60 (acts on destroy). Weapon type `s5` = 0x20e678(effect id), row lookup
in table 0x33a0b0. Damage table: `SWeaponManager` (global 0x33a530) +16 -> 32 rows x 84 bytes, damage int at
+52, copied from a template at 0x4165c0 that a static initialiser fills (0x20f2b8..0x210454). Replaying that
initialiser (`emu.py`):

| type | name | damage +52 | fire interval (table 0x33a030, s) |
|---|---|---|---|
| 0 | Gun (mntmach) | 10 | 0.1667 |
| 23 | P2K (HHandGun) | 10 | 0.0833 |
| 24 | Snowmobile gun (snomach) | 50 | 0.0833 |
| 25 | Snowmobile Rocket | 250 | 0.0833 |
| 26 | Sniper Rifle | 10 | 0.0833 |
| 27 | Ultralight gun | 30 | 0.05 |
| 29 | FOD Gun | 50 | 0.0833 |

Per-type switch, jump table 0x36f520:
- types 24, 27, 29 -> 0x14e198: `damage = table[27].damage` (offset 2320 = 27*84+52) = **30**, not multiplied by
  the damage-modifier factor; builds a `RayShell` (ctor 0x198e80, 208 bytes) with range 220.
- types 0, 23 -> 0x14dfa0: owner of physics type 10 -> 5.0; else if (auto-drive flag `SMissionManager+848` and
  the shooter is the player's vehicle) or the first-person-weapon flag -> `table[24].damage` = 50; else
  `table[0].damage` = 10; times the modifier factor. Ray if global 0x3320b0 is set, otherwise a `Shell`
  projectile (0x1fffa8).
- type 26 -> own row, range 400.

**30 or 50:** both numbers are real. The table row for the snowmobile gun is 50, but the code path for weapon
type 24 reads row 27 (30). 50 is what a type 0 / type 23 gun does when fired by the player in auto-drive.
The player's sled gun is `ssm_mg` (hands set `5.a_ssm.b_ssm.110`, strings at 0x3695b0..0x369610 in the
AICharacterHands unit, alongside `ssm_gr`, the grenade launcher). I did not verify in the weapon model file
that `ssm_mg`'s effect id is 0x22 (the id that maps to type 24). If it is, a hit is 30. Confidence: fairly
high, not certain.
`RayShell` ctor also doubles the damage when the owner is the player and bit 0x1000 of the word at 0x1009a0
is set (0x198f84; looks like a cheat/unlock flag).

### 2b. Vehicle or rider

`RayShell::CollideWithObjects` = 0x1998c0 (read). For each of the 144 physics-object slots, skipping the
shooter's own objects and inactive bodies:

```
if obj.type(+64) == 4 (Human):
    if ray owner != player object: skip          // only the player's rays can hit a Human
    c = char.matrix * char.collisionBias(+64)    // char = human+112
    if char.injuryZones(+164): radius = z[+12], height = z[+20], c.y += z[+16]
    else:                      radius = 0.35, height = 2.5
    hit = 0x211280(origin, dir, c, radius, height)     // ray vs stretched sphere (capsule)
else:
    hit = 0x211098(origin, dir, obj.position, obj.GetRadius())   // ray vs sphere
    if hit and obj is a full rigid body: refine with the body's OBB (0x1f5ce8/0x1f5de8/0x1f5eb0, 0x218d10)
if hit: ConsiderVictim(obj, hitpos, dist)        // 0x19a548
```

`RayShell::ConsiderVictim` 0x19a548: keeps the nearest hit as victim 1. A farther hit is kept as victim 2
only if it is a Human with `insideVehicle` (+140) set.
`RayShell::Fire` 0x19a3e0: one victim -> damage it. Two victims -> if victim 1 is a vehicle (type 1) or type
10, damage **victim 2 (the rider)** instead; otherwise damage victim 1.
`RayShell::DamagePhysicsObject` 0x19a710: `obj->ApplyDamage(origin, hitpos, damage, 0.25, type 2, owner)`.

So: aim at a rider's capsule -> the rider is hit even if the sled's box is in front of him; a ray through
the sled only -> the sled. One victim per shot. Both rider classes use the same zone/capsule block at
0x326860: radius 0.35, y offset 0.15, height 2.0.

Rider position. Snow: `UpdateRotPos` 0x11f4d8 via `GetRotPos` 0x11e198. SSnow: `UpdateRotPos` 0x120428 takes
the vehicle body's matrix and position (0x11fca0) and multiplies in a matrix read from the actor (0x108d48,
0x2cbb88). I did not trace where the seat marker offset enters that product, so the exact world position of
each capsule is inferred to be the seat marker; the markers put driver and gunner 0.94 apart along the sled
and 0.66 apart in height.

### 2c. Damage to a rider

`Human::ApplyDamage` = 0x17f6c0 (read):
```
if human.type(+108) == 1 or actor not active or human.dead(+116): return
if damageType == 3 and damage < 20: return                 // type 2 = bullet
... mission "shots hit" stat (0x206900) when scoreable and damage >= 5
if char has zones:
    char->NotifyZoneDamage(hitpos)            // 0x118eb0: hit point -> local cylinder (angle, height) -> zone map
    zone = char.lastZone(+168)
    damage *= char->GetZoneHitPointScale(zone, damage)   // base 0x1190f8: zone 0 -> 0, zone 1 -> 6.0, else 1.0
    char->PlayZoneInjuryAnim(zone, damage, type)
LoseHitPoints(damage)  (0x195a58, clamps at 0) ; if health <= 0: human.dead = 1, body deactivated
```
Zone map for both rider classes (0x367750, 4 columns of angle x 15 rows of height over 2.0): top 3 rows
zone 1 (head), rows 4-8 zones 2/3/4/5, rows 9-15 zones 6/7. Snow and SSnow do not override
`GetZoneHitPointScale`, so head x6, everything else x1.

At 30 a hit: Snow rider (150/155) dies in 5 or 6 body hits or 1 head hit; supersnow gunner (150/200/350) in
5/7/12 body hits or 1/2/2 head hits; supersnow driver (1000/1200) in 34/40 body hits or 6/7 head hits.

### 2d. Damage to the sled

AI cars are 1120-byte objects with vtable 0x379ef0; `ApplyDamage` = 0x189598 (`PBondCar::ApplyDamage`, 1280
instructions, only partly read). Shield (+1076) absorbs first; then `LoseHitPoints(damage)` at 0x189d58 with
the unscaled damage unless the invulnerable word (+1072) is set. Sled health is AIEl +0x4C, so 800 = 27 hits
of 30. On reaching 0 an AI car (+712 == 2) that is scoreable (+1088) counts a kill (0x206960) and clears its
scoreable flag (0x189dc4). The explosion that follows was not read.

### 2e. Deaths

Riders watch the sled: `HandleInterrupts` (Snow 0x11f468, SSnow 0x120370) puts the rider in Dying when the
vehicle's health is <= 0.

Single-seat rider killed (`AICharacterEnemySnow::PlayZoneInjuryAnim` 0x11f9a8, lethal branch, then
`DoDying` 0x11efd8), read:
- vehicle AI byte +368 = 1. +368 is `AIGroundVehicle::SetDisabled` (setter 0x138050).
- The body is detached (flags +284, +288 = 1) and thrown: velocity = sled velocity x 0.25 + sled right axis x
  rand(-1..1), +6 upward; animation `S_SM_D_Sniped0` or `Sniped1` (random); sound `HDeath`.
  If instead the sled was destroyed under him: + right x rand(-2.5..2.5), +10 upward, animation
  `S_SM_D_Explosion0/1`.
- If the sled is scoreable (+1088): one kill is counted and the sled is made non-scoreable. Then one more kill
  if the rider himself is scoreable.

Supersnow rider killed (`AICharacterEnemySSnow::PlayZoneInjuryAnim` 0x120500, lethal branch), read:
- Gunner (seat 1): animation `S_ESSM_G_Death0`, sound `HDeath`; vehicle AI byte +548 = 0. +548 gates
  `AIGroundVehicle::DoWeaponUpdate`, so the sled stops shooting (bullets and rockets) and keeps driving.
- Driver (seat 0): animation `S_ESSM_D_InjLong` (the driver has no death animation; he stays in the last
  pose, state Dead); if the vehicle attribute `IS_SNOWMOBILE` is non-zero, vehicle AI byte +368 = 1.
- `DoDying` 0x1202e0 counts a kill if the rider is scoreable.

Disabled sled (+368 != 0), read at the three places the byte is tested:
- `DoWeaponUpdate` 0x130084: no weapons.
- `DoAttackMode` 0x12e8d8: attack logic skipped.
- `DoMoveMode` 0x1305d0: takes the same branch as a destroyed car: throttle, brake and steering inputs are
  zeroed (car vtable slots 30, 31, 32, 26 at 0x130608..0x130680). So the sled coasts; it does not explode and
  its health is untouched. What it does after stopping, and whether the mission treats it as dead
  (`AIElementController::CalcMightAsWellBeDead`), was not read.

## 3. Hit reaction

Not directional, not procedural: a canned animation chosen at random, started with a 0.25 blend
(0x107d08(actor, bank, anim, 0.25), or cross-fade 0x1075e0 when a blend is already running). The zone and
damage-type arguments are ignored for the choice. State becomes 14 (Hurting) and returns to Neutral when the
animation ends (`DoHurting`: Snow 0x11efa0, SSnow 0x1202a8). Every further hit restarts it, which is the
visible jerking under sustained fire. Sound `HGrunt`.

Animation banks are numbered in the order of `data\actors\anims\snow0.txt` (driving 0, essm 1, ... sm 8);
indices are positions among the `S_` names in each bank's name table. All table entries below decode to
sensibly named animations, which is the check on that reading.

Single-seat rider, bank 8 `sm`, tables at 0x326e90:
- hurt (0x326ed8, rand 0..4): `S_SM_D_InjQuick0`, `S_SM_D_InjLong0`, `S_SM_D_Injury0`, `Injury1`, `Injury2`
  (indices 9, 8, 10, 11, 12). His aim blend rates (+376, +380) go negative, so the gun arm drops.
- other entries: arm `S_SM_D_Relax2RTF` (20), unarm `RTF2Relax` (19), idle `Idle_Loop` (7), bump `S_SM_D_Bump`
  (0), lean `LeanL_In` (13) / `LeanR_In` (16), fire `Fire0, Fire1, Fire2, Fire3, Fire0` (3, 4, 5, 6, 3), death
  by shot `Sniped0/1` (21, 22), death by explosion `Explosion0/1` (1, 2).

Supersnow riders, bank 1 `essm`, tables at 0x326f00:
- hurt (0x326f10, rand 0..1): driver `S_ESSM_D_InjQuick` / `S_ESSM_D_InjLong` (3, 2); gunner
  `S_ESSM_G_InjQuick` / `S_ESSM_G_InjLong` (8, 7).
- idle driver `D_Idle0` (1), gunner `G_Idle0` (6); bump `D_Bump0` (0) / `G_Bump0` (4); death driver `D_InjLong`
  (2), gunner `G_Death0` (5).

"Bump" is a separate, damage-free reaction: 0x11e6e0 averages a per-ski value over 4 (car vtable slot 61)
and when it reaches 0.12 the rider plays the bump animation (also through state 14).
The gunner is otherwise posed, not animated: `SSnow::DoAiming` 0x120160 sets the animation's position from the
turret angle (vehicle AI +564) relative to the sled's heading (0x10afc0).
The single-seat rider aims with two bones, `Root.Neck` and `Root.RShoulder` (`SetActor` 0x11e610, 0x1090c0).

## 4. Their shooting

### 4a. Single-seat sled: the rider shoots (AICharacterEnemySnow)

Read:
- `DoNeutral` 0x11e770: if weapon index (+88) == 1 (`ssmg`) and `TargetIsInRange` -> Arming. Leaning (sled
  lateral value beyond +-0.1) and bump take priority.
- `TargetIsInRange` 0x11f528: target = the vehicle AI's target (+420) if it has one, else the player.
  In range when distance squared <= +100 (5625 -> **75 units**; no MIS3 armed rider has a range class) and the
  target's bearing is within +-1/3 turn (**+-120 degrees**) of the rider's facing.
- `DoArmed` 0x11e9a0: out of range -> Unarming. Otherwise, if the fire flag (+172) is set and the tick counter
  has reached +144: state Firing, +144 = now + +140 (**60 ticks**), play one fire animation: index
  rand(0..4) into `Fire0, Fire1, Fire2, Fire3, Fire0`, forced to `Fire0` when `TargetIsAcquired` is false.
- `TargetIsAcquired` 0x11f768: the weapon's heading is within +-0.00556 turn (+-2 degrees) of the target.
- `DoFiring` 0x11ef30: back to Armed when the animation ends.
- The shot itself is an animation event that runs `EFireWeapon`, whose AI branch (0x14d214, already
  documented for foot soldiers) reads this rider's record through the weapon's hench-info pointer: accuracy =
  record +0x10 (20 / 30 / 40 / 60 in MIS3) plus the difficulty bonus, damage = 10 x (100 + record +0x0C)/100 =
  **10** here. `AICharacterEnemyGround` and `AICharacterEnemySnow` share that branch.

So he is a foot soldier on a sled: same 60-tick cadence, same 75 range, same accuracy roll and 10 damage,
plus the +-120 degree arc and the arm/unarm animations. The `EAIElementFireOn/Off` flag is the same +172.

Inferred, not verified: the bank has event tracks `E_SM_D_Fire1`, `E_SM_D_Fire2`, `E_SM_D_Fire3` and none for
`Fire0`. If the bullets come only from those, `Fire0` (2 of 5 picks, and always when not acquired) fires
nothing. Shots per fire animation are not decoded.

### 4b. Two-seat sled: the vehicle shoots (AIGroundVehicle)

Read:
- `DoWeaponUpdate` 0x130050: nothing if the car's health <= 0, if disabled (+368), if weapons inactive (+548,
  cleared when the gunner dies) or if there is no target (+420). With `HAS_TURRET` (+300) it calls
  `TurnTurret`. Then by attack mode (+132): 9 bullets only, 10 rockets only, otherwise bullets if +301,
  rockets if +302, missiles if +303.
- `TurnTurret` 0x12f170: turret angle (+564, in turns) steps 0.005 turn per tick toward the target's bearing,
  shortest way, inside an arc read from the vehicle attribute `TURRET_RANGE` (degrees; supersnow.atr does not set it, so the default applies).
- `FireBullets` 0x12f730: needs target, +520 == 0, +460 != 0. With a turret it fires only when the "turret on
  target" byte (+568) is 1; without one it needs a clear shot (0x12f530, range +464) and the target within
  about 8 degrees of straight ahead (dot > 0.99). While it may fire it holds the gun effects (ids 9 and 72) in
  state 8 and sets the audio flags; a tick counter (+550) fires one shot (effect state 10) and reloads to
  `round(ticksPerSecond x +552)`. So +552 is **seconds between single shots**; negative means no bullets.
- The effect's `EFireWeapon` takes the non-player-vehicle branch (0x14d710): damage factor =
  (100 + vehicle AI byte +305)/100 clamped 0..2; accuracy = byte +304 + difficulty bonus (0x208428, the same
  0 / 12 / 25) clamped 0..100. Gun (type 0): base aim is the vehicle AI's bullet direction (+576), or straight
  at the player if the car has `AI_GOODAIM` (supersnow has not). A roll under the accuracy uses the base aim
  exactly; otherwise yaw and pitch are offset by 2 x k x sin(tick x 0.02 + phase) with k = 0.015 / 0.01 / 0.005
  for difficulty word (`SMissionManager+952`) 0 / 1 / 2. Damage = `table[0]` = 10 x factor.
- Those bytes and +552 come from the active AICo command record (160 bytes), applied at 0x146520..0x146880:
  +100 float seconds between shots, +135 or +146 machine guns on, +144 rockets, +145 missiles, +147 accuracy,
  +148 damage modifier, +122 attack mode.

Initial commands (AIEl +0xF8 link) of the MIS3 two-seaters (`aico` tool):

| AIEl | AICo | seconds between shots | damage modifier | damage per hit |
|---|---|---|---|---|
| 25 | 6 | 0.1 | -50 | 5 |
| 55, 57 | 51, 52 | 0.2 | -50 | 5 |
| 58 | 53 | 0.2 | -40 | 6 |
| 59 | 54 | 0.1 | -30 | 7 |
| 36 | 17 | 0.8 | 0 | 10 |
| 2, 47 | 16, 42 | -1 (no bullets) | 0 | - |

Accuracy byte +147 is 0 in all 79 MIS3 commands, so the gun's accuracy is the difficulty bonus alone.
`EAICommand` events can replace the command later; I listed only the initial ones.

The single-seat sled also has `HAS_MACHINEGUNS=1`, so `AIGroundVehicle::FireBullets` can run for it too, on
top of the rider's own shots, when its command enables guns (commands 23 and 41 for sleds 0 and 46 have
+135 = 1 and seconds-between-shots 0.0, which as coded reloads the counter to 0, i.e. a shot every tick while
the target is dead ahead). Whether the single-seat model actually has gun effects 9/72 to fire was not
checked; treat as unresolved.

### 4c. Comparison

| | foot soldier | single-seat rider | two-seat sled gun |
|---|---|---|---|
| who fires | the character | the rider (class Snow) | the vehicle AI; gunner is a pose |
| cadence | one fire animation per 60 ticks | same | single shots every 0.1 to 0.8 s, from the command |
| range | 75 (x2 for range class 2/4) | 75, and target within +-120 degrees | vehicle AI target logic (+460/+464), turret on target |
| accuracy | AIEl +0x68 + bonus | rider record +0x10 (20..60) + bonus | command byte +147 (0) + bonus |
| miss | up to 0.03 rad per axis | same branch | sinusoidal offset, 0.03 / 0.02 / 0.01 rad peak by difficulty |
| damage | 10 x (100 + mod)/100 | 10 | 10 x (100 + command mod)/100 = 5 to 10 |
| stops when | dead, fire flag off | dead, out of arc/range, fire flag off | gunner dead, driver dead, sled dead |

## 5. Not determined

- Whether `ssm_mg` really maps to weapon type 24 (decides 30 against 50).
- Global 0x3320b0 (ray or projectile for type-0 guns) and what sets it. Enemy bullets that are `Shell`
  projectiles (0x19cd90, speed 200 +- 30, `Shell::Simulate` 0x19d080) hit through the rigid-body contact
  mask, not through the capsule test.
- Number of bullets per rider fire animation; the `E_SM_D_Fire*` event tracks are not decoded.
- Exact seat transform of the supersnow riders (where the marker offset is applied).
- The default `TURRET_RANGE` arc and how the "on target" byte +568 is set (end of `TurnTurret` not read).
- `PBondCar::ApplyDamage` beyond the health subtraction (tyre zones, explosion), and what a coasting,
  driverless sled does next or how rules see it.
- Rider record +0x18 (0x1e everywhere).
- Tick length: the code counts simulation ticks (`Simulation+3524`) and converts seconds with
  `Simulation+3516`; I did not read that value.
