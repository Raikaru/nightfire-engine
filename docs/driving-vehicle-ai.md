# AI enemy vehicles in DRIVING.ELF — reverse-engineering report

All addresses are in the shipped `DRIVING.ELF`. Function names come from `DRIVING.SYM` (a larger dev build);
I matched them to shipped code by order and by content (calls, strings, field accessors). Where a name is
only a size/order match I say so. "Read" = I read the instructions. "Inferred" = my interpretation.

Working files (all in a scratch folder that is not kept):
`va/dz.py` (annotating disassembler: `python3 dz.py <hexstart> <hexend>`), `va/names.txt` (address→name map),
`va/vsum.txt` (decoded AICo + vehicle AIEl table for Alpine Escape, produced by `vsum.cpp`), `aiel2.cpp`, `aico2.cpp`.

## 0. Class and function map

| Thing | Address | Confidence |
|---|---|---|
| `AIElementController::Update` | `0x12bec8` | read |
| `AIElementTracking::Update` / `SetWakeRange` | `0x12afb8` / `0x12b100` | read |
| `AIElementController::WakeUp(AIElement&)` | `0x12cb08` | read |
| `AIElementController::GoToSleep` / `ForceVehicleToSleep(AIVehicle*)` | `0x12c740` / `0x12da78` | read |
| `AIElementController::RedirectCarpElement` | `0x12c608` | symbol match |
| `Simulation::SpawnCarObject(class, name, colour, dir, pos)` | `0x1ff850` | read (allocates "PBondCar", 1120 bytes) |
| `Simulation::SpawnHelicopterObject(name, dir, pos, 0)` | `0x2003c8` | read (allocates "PHelicopter") |
| `PBondCar::PBondCar` | `0x1862c0` | read (strings) |
| `AIVehicleController::RegisterSimCar` | `0x13f118` | read |
| register player / agent / traffic | `0x13f618` / `0x13f748` / `0x13f868` | read |
| `AIVehicleController::UpdateAgentGroundVehicles` | `0x13ed38` | read |
| `AIGroundVehicle::Update` | `0x12e350` (type jump table `0x36b510`) | read |
| `SetNavigateMode` / `SetTargetMode` / `SetAttackMode` / `SetSecondaryTarget` / `GetTargetPos` | `0x12e468` / `0x12e670` / `0x12e6f8` / `0x12e770` / `0x12e7d0` | read |
| `DoAgentStateUpdate` | `0x131770` | read in part (control flow; vector maths skimmed) |
| `DoAttackMode` (sets desired speed) | `0x12e808` | read |
| `DoMoveMode` (picks the steering point, calls DriveToPoint) | `0x130508` | read |
| `UpdateNavPos` | `0x130140` | skimmed |
| `DriveToPoint(point, speed)` | `0x133f60` | skimmed (gas/brake part read) |
| `CheckAgentRoadNetworkCollision` (lane weights, ram) | `0x135f70` | skimmed |
| `WRoadNav::InitAtPoint` / `IncNavPosition` / `FindClosestSegmentInd` / `CalcNextSegmentRandom` | `0x225c48` / `0x224e00` / `0x225490` / `0x2235c8` | names by order; the parts quoted below were read |
| `AIVehicle::SetSplinePath` / `SetNextSplinePath` / `GetSplinePath` | `0x13dfd8` / `0x13e058` / `0x13e0b0` | read |
| `AISplinePath::AISplinePath(AISpline*)` | `0x13da80` | read |
| `RPathEngine::RPathHandle::Init` / `Update` | `0x1b1258` / `0x1b14b8` | read |
| `AIHelicopter::Update` / `NewState(AICommand*)` | `0x138ef0` / `0x138fa8` | read |
| `PBondCar::ApplyDamage` (vtable slot +24) / `Simulate` | `0x189598` / `0x188200` | death parts read |
| `AICharacterEnemySnow` damage notify / `DoDying` / per-frame check | `0x11f9a8` / `0x11efd8` / `0x11f468` | read |
| `SMissionManager::IncKills(int)` | `0x206960` (manager +964) | read |
| Event destructors: `EAICommand` `0x145ff8`, `EActivateAIElement` `0x1476b8`, `EDeactivateAIElement` `0x14b510`, `EKillAIElement` `0x150748`, `EPathSetDesiredThrottleStatic` `0x152cb0`, `EPathChangeThrottleStatic` `0x151dc0`, `ESetNextAISpline` `0x158370`, `EPathSetTimeStatic` `0x153340`; path-handle resolver `0x145d00` | | read |

`AIGroundVehicle` field map (read from the tiny accessor functions at `0x137f58..0x1381f0`, which survive in the
shipped build): +0 vehicle type (1 ground, 2 helicopter), +80 `AISplinePath*`, +84 `WRoadNav*` ("DriveToNav"),
+88 active, +92 valid command, +112 type (1 player, 2 auto-drive, 3 spline, 4 traffic, 5 agent), +120 navigate mode,
+128 target mode, +132 attack mode, +136 current `AICommand*`, +140 desired speed, +148 update state (0 = full
update this frame), +216 lane weight width, +280 is-sub, +281 use ceiling/floor, +284/+288 ceiling/floor,
+300..303 has turret / machine guns / rockets / missiles, +304 accuracy, +305 damage, +308 recorded-speed offset,
+312 speed limit, +316 speed scaler, +320 reversing, +324/+328 ram cooldown / ram timer, +332 ram frequency,
+336 lead scaler, +340 collision avoidance, +344 recorded glue, +348 frames with no wheel on ground,
+352 steering disabled, +356 smoke timer, +368 disabled, +416 force full update, +420 primary target
(`AIGroundVehicle*`), +424 target position, +456 computed goal position, +464 distance to goal, +480 unit
direction to goal, +496 steering point, +508 target's road segment, +512 default target, +516 secondary target
(`AIElement*`), +520 "no drivable line to target" flag, +544 min distance to target, +548 weapons active,
+552 rate of fire.

## 1. Creation

### 1.1 Where and when (read)
`AIElementController::Update` (`0x12bec8`) runs every frame over all `AIEl` records (controller: +12 records,
+20 one 80-byte `AIElementTracking` per record, +64 count; caps at +0/+4/+8 for characters / vehicles /
helicopters, live counts at +68/+72/+76). Objects are built in `WakeUp` (`0x12cb08`) and destroyed in
`GoToSleep` (`0x12c740`). There is no object while an element is asleep.

### 1.2 `AIEl` record (256 bytes) for a vehicle
| Offset | Meaning | Evidence |
|---|---|---|
| +0x00 | 4x4 matrix. Row 2 (+0x20) = forward, row 3 (+0x30) = position | passed as dir/pos to `SpawnCarObject` |
| +0x40 (u16) | flags, see below | read |
| +0x42 (u16) | difficulty filter, jump table `0x36b1e0`, compared with mission manager +952: 0 any, 1 = difficulty 1 or 2, 2 = only 2, 3 = only 0, 4 = only 1, 5 = 0 or 1, 6 = 0 or 2 | read (all alps records are 0) |
| +0x44 | kind: 0 soldier on foot, 1 vehicle | read |
| +0x48 | run-time state: 0 asleep, 1 awake, 2 dead (never wakes again) | read |
| +0x4C (float) | health. The vehicle keeps a *pointer* to this word (`0x195a08`), so health lives in the record | read |
| +0x50 | run-time: the AI object (`AIGroundVehicle*` / `AIHelicopter*`; for kind 0 the `AICharacter*`) | read |
| +0x54 | vehicle type name, char[32] (for kind 0 this slot is reused for a run-time pointer) | read |
| +0x74 (byte) | car colour, 3rd constructor argument (`PBondCar(CarClass, char*, unsigned colour, ...)`) | read; name from symbol |
| +0x77 (byte) | 1 = helicopter (`SpawnHelicopterObject`), 0 = car (`SpawnCarObject`). This is the `01000000` word | read |
| +0x78 | not read by `WakeUp` | unknown |
| +0x7C | crew count N | read |
| +0x80 + 32*i | crew record i (below) | read |
| +0xE0, +0xEC | run-time: crew `AICharacter*` / crew `Human*` (4 bytes each per crew member) | read |
| +0xF8 | `{u16, "sr"}` reference to the element's **default `AICo` command** | read |
| +0xFC | run-time: the `PBondCar*` / `PHelicopter*` | read |

Crew record (32 bytes): +0 seat type (jump table `0x36b200`): 3 = `AICharacterEnemyWindow` at attach point
`AIC_EWIND_POS`, 4 = sunroof (`AIC_ESUNR_POS`), 14 = `AICharacterEnemySnow` (`AIC_ESNOW_POS`), 15 =
`AICharacterEnemySSnow` gunner (`AIC_EVGUN_POS`, ctor flag 1), 16 = `AICharacterEnemySSnow` driver
(`AIC_EVDRI_POS`), 17 = Bond (`AIC_BOND_POS`). +4 character model index (table `0x327ba8`: 21 = `h_snow`,
22/23 = `h_snowt`). +8 weapon index (table `0x327b90`: 1 = `ssmg`, 2 = `bazooka`, others null = none). +20 float
crew health (must be > 0 or the seat is skipped; again used through a pointer). +28 accuracy class (2 or 4
multiplies character +100 by 4; 3 or 5 by 9). **So the "seven words from +0x74" are: colour/heli word, unknown,
crew count, then the first crew record (type, model, weapon, ...). `+0x90` (20/30/40/60) is crew[0]+16 and
`+0x94` is crew[0] health.** I did not find what crew +12 (the van's -100), +16 and +24 (always 30) do.

Flags at +0x40 (read):
- `0x01` "willing to die" (`0x12dc30`). On sleep the current position is *not* written back to the record.
- `0x02` deactivated. `EActivateAIElement` clears it, `EDeactivateAIElement` sets it. A deactivated element
  never wakes and is put to sleep if awake.
- `0x04` not willing to sleep (`WillingToSleep` = bit clear, `0x12dc18`): stays awake outside the wake range.
- `0x08` vehicle: car class 2 (AI agent) instead of 4. **Class 4 cars get no AI controller at all**
  (`RegisterSimCar` only handles classes 0, 2, 3), so `EAICommand` cannot drive them.
- `0x10` run-time: already added to the mission's enemy total (manager +988, 1 + crew count).
- `0x40` not an enemy: not counted, `SetScoreable(false)`, crew not scoreable.
So the ids seen decode as 10 = 8+2, 11 = 8+2+1, 14 = 8+4+2, 64 = 0x40, 66 = 0x40+2, 70 = 0x40+4+2,
74 = 0x40+8+2, 78 = 0x40+8+4+2.

### 1.3 Model name → class (read)
The name does not pick a C++ class. Every ground vehicle is a `PBondCar` (vtable `0x379ef0`), created by
`Simulation::SpawnCarObject`, which loads `data\car\model\<name>` and an attribute store. Behaviour differences
come from attributes looked up by name at run time (`IS_HELI`, `IS_TANK`, `IS_SNOWMOBILE`, `HAS_TURRET`,
`HAS_MACHINEGUNS`, `HAS_CANNONS`, `HAS_ROCKETS`, `HAS_MISSLES`, `HAS_SIREN`, `TYRES_INVUNERABLE`).
- `small_snowmobile`: `PBondCar` + `AIGroundVehicle` (type 5 agent) + one `AICharacterEnemySnow` rider.
- `supersnow`: `PBondCar` + `AIGroundVehicle` + two `AICharacterEnemySSnow` (gunner type 15, driver type 16).
- `paris_bombvan`: `PBondCar`, class 4 in alps (flag 0x08 clear) so no AI controller, + one
  `AICharacterEnemyWindow`.
- `openheli` with +0x77 = 1: `PHelicopter` + `AIHelicopter` (`RegisterSimHeli` `0x13f2e8`).
- `junglesnow`, `paris_hench` records in alps have no crew.

`RegisterAgentGroundVehicle` (`0x13f748`) sets: vehicle type 1, active 1, **valid command 0**, type 5, lane
weight width 3, has-turret from the attribute. After spawning, `WakeUp` also deletes any traffic car within
(its radius + 6) of the spawn point, and if record +0xF8 is non-zero queues `EAICommand(default command)` for
the new AI object.

## 2. Wake / sleep (read)

`AIElementTracking` (80 bytes): +0 next update tick, +4 update interval (1 when in range, grows to 4 when
out), +8 distance to the player, +12 priority, +16 awake range (default **200**), +20 asleep range (default
**220**), +24 in-range flag, +28 keep-awake mark, +48 tracked position.

Per frame, per element (`Tracking::Update` `0x12afb8`): skip if state is 2. In range = distance < awake range.
An awake element goes to sleep when distance > asleep range, or when flag 0x02 is set (and it is willing to
sleep, flag 0x04 clear).

Then the controller: an asleep element with flag 0x02 clear that is in range (or has flag 0x04) is a wake
candidate. If all candidates fit under the caps they are all woken. Otherwise the in-range list is sorted by
priority (`qsort`, compare `0x12dbf0`), not-willing-to-sleep elements are kept first, the rest fill the
remaining budget, and awake elements that did not get a slot are put to sleep.

So **activation is only the flag**: `EActivateAIElement` does not create anything; the object appears on the
next controller update if the player is within 200 units (or the element has flag 0x04). There is a
distance-based wake in addition to the event, and both conditions must hold. `EAIElementSetWakeRange` (id 264,
`0x1471e0`) sets awake = v and asleep = v + 20; alps does not use it.

`GoToSleep` for a vehicle: writes the pose back to the record unless flag 0x01; deletes crew and the car; then
state = 0 (can wake again) only if health > 0, `GetResetAvailable()` is 0 and no tyre is shredded; else state 2.

`EActivateAIElement(el, filter)`: second argument is a trigger filter, same rule as for `EAICommand` below.
`EDeactivateAIElement(el)`: sets flag 0x02 and, for vehicles, calls `ForceVehicleToSleep` at once.

## 3. Commands

### 3.1 `AICo` record (160 bytes) — read from the `EAICommand` destructor
| Offset | Meaning (setter name from the symbol file) |
|---|---|
| +0x00 | 4x4 matrix, rotation only (position row is 0). Used only when teleporting |
| +0x40 | 3 floats: target position |
| +0x4C | `SetMinDistToTarget` (AI +544) |
| +0x50 | `SetSecondaryTarget`: `AIElement*` reference (none set in alps) |
| +0x54 | not read by the ground-vehicle path |
| +0x58 | helicopter only: `AIHelicopter` +284 = max(v, 3) (10 or 20; probably height, not confirmed) |
| +0x5C | `SetSpeedScaler` (AI +316), 1.1 almost everywhere |
| +0x60 | `SetSpeedLimit` (AI +312) |
| +0x64 | `SetRateOfFire` (AI +552) |
| +0x68 | `SetRamFreq` (AI +332): chance per decision that a ram starts |
| +0x6C | `SetLeadScaler` (AI +336) |
| +0x70 | start speed: if not 0 and not 1.5, linear momentum = forward × v × mass (i.e. speed v along the car's forward) |
| +0x74 | start spin: if not 0, angular momentum = const vector at `0x36e380` × v × mass |
| +0x78 (byte) | target mode: 0 = the player's vehicle, 1 = the position at +0x40 |
| +0x79 (byte) | navigate mode, see 3.3 |
| +0x7A (byte) | attack mode, see 3.4 |
| +0x7B (byte) | teleport: delete traffic near +0x40, then `ResetCar(pos = +0x40, dir = matrix forward row)` |
| +0x7C (byte) | 1 = collision avoidance OFF (AI +340 = (byte == 0)) |
| +0x7D (byte) | `SetRecordedGlue` (AI +344) |
| +0x7E (s8) | if >= 0: `WRoadNav` +176 = exit index to take at the next junction with 3+ exits (used once, then reset to -1) |
| +0x7F (byte) | `WRoadNav` +4 = **route id** (see 4.2) |
| +0x80 | `AISpline*` reference, used by navigate mode 5 |
| +0x84, +0x85 | `WRoadNav` +177, +178: junction preference flags (exact meaning not decoded) |
| +0x86 | `SetUseCeilingFloor`; +0x88 / +0x8C floats ceiling / floor |
| +0x87, +0x92 | machine guns on if either is set (only if the model has `HAS_MACHINEGUNS` or `HAS_CANNONS`) |
| +0x90 | rockets on (needs `HAS_ROCKETS`) |
| +0x91 | missiles on (needs `HAS_MISSLES` or `HAS_TORPEDOS`) |
| +0x93 (s8) | `SetAccuracy` |
| +0x94 (s8) | `SetDamage` (values such as -50, -40, -100 in alps) |

The packed words the caller saw decode as: word 30 = bytes {target, navigate, attack, teleport};
word 31 = {no-collision-avoidance, glue, junction exit, route id}; `01000000` at +0x84 is byte +0x87
(machine guns); `00010101` at +0x90 is rockets, missiles, machine guns.

### 3.2 `EAICommand(cmd, filter, target, 0)` destructor `0x145ff8` (read)
Object: +4 cmd, +8 filter element, +12 target element, +16 direct AI object (0 from scripts; set when `WakeUp`
queues the default command), +20 the firing trigger, +24/+28 firing-context +56/+60 (which body hit the trigger).

1. If cmd is 0, do nothing.
2. If fired by a trigger:
   - filter set: the filter element must be awake and the body that hit the trigger must be that element's
     vehicle, else the event does nothing. On a match the trigger's enabled bit is cleared.
   - no filter: if the trigger has type bit 0x4, the hitter must be the player's vehicle; then the trigger is
     disabled.
3. Choose the receiver: the direct object, else the target element's object, else (target 0) the **player's own
   `AIGroundVehicle`**. If the target element is given and the attack mode is not 9 or 10, `cmd` is also stored
   in the element's +0xF8, so it becomes the default command at the next wake (this happens even if the
   element is asleep).
4. Receiver is a foot soldier: target mode 0 clears its custom target; otherwise custom target = +0x40.
5. Receiver is a ground vehicle (must be active; ignored if it is already running this same command): optional
   teleport, then all the setters in the table, start speed/spin, `ForceFullUpdate`, valid command = 1.
6. Receiver is a helicopter: `AIHelicopter::NewState(cmd)`.

### 3.3 Navigate mode (byte +0x79) — `SetNavigateMode` `0x12e468`, `DoMoveMode` `0x130508` (read)
- 0: leave the current mode unchanged.
- 1: hold. Steering point = own position; agents call `DriveToPoint(own position, 0)`, i.e. brake to a stop.
- 2: steer straight at the goal, off the road network: steering point = own position + (unit direction to
  goal, AI +480) × look-ahead; `CheckAgentDirectCollision` if avoidance is on.
- 3: road network, seeking the goal (`WRoadNav` mode 3 picks exits by direction, `0x223a30`).
- 4: road network on a **tagged route**: `WRoadNav::InitAtPoint` only accepts segments whose flag word (+80)
  has 0x8 and whose byte +90 equals the command's route id (read at `0x225644..0x225664`); next-segment choice
  is `0x2235c8`. Sets AI +296 = 10 (2.5 for `IS_HELI`) and a staggered phase at +292.
- 5: spline. The car is not driven; each frame its rigid body is reset to the `AISpline` path pose (see 5).
For 2, 3 and 4 the steering point then goes to `DriveToPoint(point, desired speed)`.

### 3.4 Attack mode (byte +0x7A) — `DoAttackMode` `0x12e808` sets the desired speed (AI +140) (read)
Speed is 0 whenever the car is dead (agent health <= 0), EMP'd, or disabled (+368).
- 1: go to the goal position. Distance <= 2.5: speed 0. Distance <= max(10, min distance): speed = 0.5 ×
  distance. Else speed = speed limit.
- 12: constant 7.5.
- 13: pursue. Base 30. With a reachable target of speed Vt and distance D, and M = min distance:
  D < M: ramming → max(30, Vt × scaler); else if the target is ahead → 0.8 × Vt. D >= M: max(30, Vt ×
  min(scaler, 0.75 × D / max(M, 1))), multiplied by scaler again when D > 2M or a ram is active. In navigate
  mode 4, if the car's forward is more than 45 degrees off the direction to the goal, speed = 0.6 × Vt and the
  ram is cancelled. No line to target: max(25, Vt × scaler). Finally capped at the speed limit. If the model
  has `HAS_SIREN` the siren is switched on.
- 14: pace. Target ahead or closer than M: Vt × scaler; target behind: 0.8 × Vt; no line: 25. Clamped to
  [10, speed limit].
- 15: recorded. Base = the current road segment's speed (segment +76). With glue on and a target: if D < M × k
  or the target is ahead → max(base, 1.1 × Vt); if D >= 2 M k → 0.75 × base; if D >= M k → max(0.85 × base,
  0.85 × Vt). Capped at speed limit × k; 0 while the smoke timer runs; multiplied by the recorded-speed offset
  (+308). k is `0x208468(mission manager)` (not decoded; looks like a difficulty scale).
- anything else (0, 3, 9, 10 on a ground vehicle): speed 0.
Attack modes 9 and 10 are the two the command is *not* remembered for; in alps they are only sent to
helicopters. I did not decode what weapons each attack mode enables (`DoWeaponUpdate` `0x130050` not read).

### 3.5 Helicopters — `AIHelicopter::NewState` `0x138fa8` (read, behaviour not)
Target = the player. Attack mode defaults to 10; a non-zero command byte replaces it. Navigate mode 5 engages
the spline. Speed scaler, speed limit, |min distance| (floor 5), +0x58 and rate of fire are copied. Attack mode
9 or 10: +0x40 is a position to fly to; otherwise +0x40 is the "attacked position". Attack mode 2 teleports the
helicopter to +0x40 with the matrix orientation. I did not read `DoAgentLogic` (`0x139be8`, 5.8 KB), so what
modes 3, 9 and 10 do in flight is not determined.

## 4. Driving (ground agents)

### 4.1 Per frame (read)
`UpdateAgentGroundVehicles` (`0x13ed38`) gives one agent per frame a full update (update state 0, round robin)
and the rest a light one, then calls `AIGroundVehicle::Update`. **`Update` returns at once unless active and
valid command are both set**, so a freshly woken car sits still until its first `EAICommand` runs. For type 5:
`UpdateStuck` → `DoAgentStateUpdate` → `DoAttackMode` → `DoWeaponUpdate` → `DoMoveMode`.

`DoAgentStateUpdate` (partly read): refreshes the primary target from the secondary-target element (cleared
if that element is asleep); counts down smoke, ram cooldown and ram timers; every 5 T (T = `Simulation`
+3516) rolls `random < ram frequency` to start a ram (timer 3 T, or T when the target's car class is 1);
computes the goal (+456), distance (+464) and direction (+480) from the target vehicle or the target
position; in navigate mode 3 leads the target by the lead scaler; and re-seeds `WRoadNav` (`InitAtPoint`) when
the car has been airborne for T frames, when it faces more than ~100 degrees away from the route, or on a new
command. With attack mode 13 it also flips between navigate 3 and 2 (road ↔ straight at the target) on a
60-tick timer; that code only runs when the mode is already 2 or 3, not for route mode 4.

### 4.2 Where it goes (read / inferred)
`UpdateNavPos` (`0x130140`) keeps a point (`WRoadNav` +32) running along the road network a look-ahead distance
in front of the car (`IncNavPosition`, `0x224e00`). `DriveToPoint` steers at it. So in modes 3 and 4 the car
follows the road network (the `rn` / `rs` data), not a spline and not the player directly.

For Alpine Escape the default commands (table in `va/vsum.txt`) show that almost every enemy sled is
`target 0 (player), navigate 4, attack 13` with its own route id (2, 7, 11, 12, 17, 28, ...), a speed limit of
17 to 25, a start speed of 0 to 12, and ram frequency 0.1. Inferred: each sled drives a route authored for it
in the road data and only its *speed* reacts to the player. Rams happen through lane choice:
`CheckAgentRoadNetworkCollision` (`0x135f70`) weights lanes across the road, and while the ram timer runs and
the car is aligned it favours the lane the target is in (weight -64 instead of a penalty). That whole function
is skipped when collision avoidance is off.

### 4.3 How fast (read)
`DriveToPoint(point, desired)`: error = desired − forward speed; gain = clamp(|error| / 15, 0.05, 1).
Below desired: gas = gain. Above it by more than 2.5 (or desired < 5): brake = gain. Desired < 0.05: brake 1
while moving, then handbrake. It also handles reversing when the point is behind (cosine < −0.15, back to
forward at > 0.7) and when `BarriersInPath` reports a block.

## 5. Splines and the path events (read)

Navigate mode 5 creates an `AISplinePath` (176 bytes): an `RPathEngine::RPathHandle` at +96 over the
`AISpline`'s `PathInfo` (spline +64), plus the spline's apply-transform at +112. A new handle starts running
with throttle 1, desired throttle 1, acceleration 1, delay 0, and speed factor 0.5. Each frame `DoMoveMode`
calls `RigidBody::ResetObject(handle pose × transform)` and sets velocity and momentum from the handle, so the
car is animated along the spline rather than driven.

`RPathHandle::Update`: if running, and the accel delay (frames) has run out, throttle steps toward desired
throttle by `acceleration` per update (not scaled by time); path time += dt × throttle × speed. Past the end:
switch to the queued next path if any, else clamp, throttle 0, stop. Reaching throttle 0 = desired 0 also
stops it.

All four events find the handle with `0x145d00(instance, element)`: instance given → that world instance's
path; else element given → that awake vehicle's spline path; **both 0 → the player's own spline path** (the
one `EControlToSpline` engages).
- `EPathSetDesiredThrottleStatic(inst, el, v)`: desired throttle = v (1 = authored speed).
- `EPathChangeThrottleStatic(inst, el, delay, accel, v)`: accel delay = delay frames, acceleration = accel per
  update, desired throttle = v, running = true.
- `EPathSetTimeStatic(inst, el, t)`: path time = t × duration (ignored if the handle is slaved, +160).
- `ESetNextAISpline(el, spline)`: for the element's vehicle (el 0 → the player): if it has no spline path,
  start one on `spline`; otherwise queue `spline` as the next path.

## 6. Death (read unless marked)

- Health reaches 0 in `PBondCar::ApplyDamage` (`0x189598`): if the car is scoreable (+1088) `IncKills(1)` and
  `SetScoreable(false)`; `SetVisualDamage(1,1,1,1)`; random spin values at +576/+580. From then on
  `DoAttackMode` gives speed 0 and `DoMoveMode` zeroes steering and gas and brakes, so the wreck slows to a
  stop. **I found no explosion spawn and no removal for an ordinary car**: no call to
  `Simulation::SpawnExplosion` (`0x200088`) or `SpawnExplosionObject` (`0x200200`) exists in the `PBondCar` or
  AI-vehicle code. `ApplyDamage` does send stimuli to the model's animation handle
  (`RAnimEngine::Handle::ProcessStimuli`), so a fireball may come from the model's own animation data; not
  determined.
- The wreck is deleted when the element goes to sleep (out of range or deactivated); with health <= 0 the
  state becomes 2, so it never returns.
- `PBondCar::Simulate` (`0x1893b8..`) force-sleeps a dead class-2 car at once only when its type name is
  exactly `tunnel`, `openheli` or `redheli` (and its animation has finished).
- Rider (`AICharacterEnemySnow`): when the rider's health runs out (`0x11f9a8`) the car's AI is disabled
  (+368 = 1), so the sled brakes to a stop, and the rider enters dying. `DoDying` (`0x11efd8`): if the *sled*
  is dead the rider is thrown (random sideways ±2.5, up 10, "HScream"); if only the rider died (sideways ±1,
  up 6, "HDeath") the sled's kill is credited too. The rider's own kill is credited if scoreable. A check at
  `0x11f468` puts the rider into dying whenever the sled's health is <= 0.
- `EKillAIElement(el, n)` (`0x150748`): applies 1,000,000 damage through the object's damage function (vtable
  slot +24) at the element's tracked position, direction = position − player position. Soldier: the `Human`
  at record +0x54; vehicle: the car/helicopter at +0xFC. If n != 0 it first credits the kill itself
  (`IncKills(1)` and clear the scoreable flag) when the object is still scoreable. n = 0 skips that step. In
  alps every n = 1 use targets a foot soldier (elements 31, 32, 33, 35).
  Caveat: for vehicles the n != 0 branch reads the scoreable flag at car +312 and helicopter +1088, which is
  the reverse of where `WakeUp` and `SetScoreable` put them (car +1088, helicopter +312). Either an original
  bug or I misread one branch; it does not affect alps.

## 7. Not determined
- Whether and how a destroyed sled shows an explosion (see 6).
- `AIEl` +0x78, crew record +12, +16 (the 20/30/40/60 value) and +24.
- `AICo` +0x54; exact meaning of the junction flags +0x84/+0x85; the unit of the +0x58 helicopter value.
- The factor `0x208468` used by attack mode 15 and by the secondary-target speed cap.
- What car class 1 is (several rules test "target's class == 1").
- `DoWeaponUpdate`, `TurnTurret`, `Fire*`: when the vehicle's own guns fire, and what accuracy/damage do.
- `AIHelicopter::DoAgentLogic`: flight behaviour per mode.
- How route ids are stored in the `rs` records beyond "flag 0x8 at segment +80, id at byte +90" (run-time
  segment layout; I did not map it back to the file format), and the per-segment speed at +76.
- `DriveToPoint` steering gain and `GetLookAhead` were not read in detail.
