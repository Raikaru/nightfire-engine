# Single-player status and open work

Running notes on what has been checked against the PS2 code, what is simplified or inferred, and what is
still open. Written 2026-12-03, as of commit `6838b13` on `gameplay-parity`.

"Checked against the PS2 code" means the routine was disassembled from `ACTION.ELF` with
`build/nfmips <ACTION.ELF> disasm <addr> [count]` and the rule read from it. "Played" means someone
played it in the port. Most items here were only run headlessly (the map loads and runs a few hundred
frames with Bond standing at the start), which proves very little about behaviour.

Line numbers quoted from the audit are as of commit `1666b47` and will have drifted.

## Tools for checking things

- `build/nfmips ../.local/disc/ACTION.ELF disasm 0x<addr> <count>` and `... symbols <substr>`.
- `build/nfdump ../.local/disc placements <level.bin> [class]` prints every placed object with its params.
- In a mission: F7 objectives and channels, F8 NPC capsules, F9 world markers (lights, start points, NPC,
  spawner and pickup placements, live NPC state), F10 kills the aimed-at NPC.
- `nightfire --mission <bin> --debug mission,collision,markers,kill=N --frames N --shot out.bmp` for
  headless runs. `--channel CH=VAL` presets a switch channel. `--difficulty 1|2|3` (1 is easiest).
- `--lighting original` output of `07000014.bin` at 120 frames is compared byte-for-byte against a saved
  baseline after every change, to prove the classic render path is untouched.

## Facts about the original worth remembering

- Switch channels: 256 bytes at `0x26fc90`, previous-frame copy at `0x26fd90`. `Init_SwitchChannels`
  (`0x134310`) clears them, and `ResetMap_GameInit` (`0x1d5080`) only calls it on a fresh mission start.
  The table survives into the next section of the same mission.
- `GameState` is at `0x2a3768`: `+0xc` level id, `+0x10` pending level, `+0x28` difficulty (1 easy,
  2 normal, 3 hard), `+0x34` frame counter.
- `Mission_Init` (`0x182270`) presets only the objectives of the current and later sections. Channel 98
  on means mission success, 99 means failure (`Mission_Update`, `0x182c60`).
- Text label `0x02000003` is "Door Unlocked". `0x0200000b` is "Press Action to open door".

## Done and checked against the PS2 code

| Area | Rule | Routine | Played |
|---|---|---|---|
| Door locks | Locked while the p3 channel is off, on every level. Channel 200 is never set, which is how "Door_Locked" leaves stay shut. | `Door_IsLocked` `0x136810` | Yes |
| Locked door, Action | Only plays the door's p7 sound. No text. Doors with p7 = `0xffff` are silent. | `Door_Activate` `0x135be0` | Yes |
| Unlock edge | "Door Unlocked" text and the door opens towards the player. Text is skipped on `07000014` and `0700004a`. | `Door_Update` `0x1363c8` | Partly |
| Door p11 | A player's Action is ignored (two doors on Countdown). | `Door_Activate` | No |
| Hurt volumes | p1 damage, p2 enable channel, volume is the placed mesh. | `Hurt_Create` `0x17e870`, `Hurt_Update` `0x17e5d0` | Yes |
| Inverters | While p0 is on, p1 is cleared. | `InverterTrigger_Update` `0x1b30a8` | No |
| Keypads | Any type-0 lock with a p5 channel. p6 set means it starts unlocked on difficulty 1. | `Lock_Create` `0x1ae1f8`, `Lock_Update` state 1 | Yes |
| Channel carry | Whole table carries to the next section; the channel that fired the load is cleared. | `ResetMap_GameInit`, `Trigger_Update` `0x1b1a78` | Yes |
| Weapon drops | Pickup starts at the gun matrix and falls under gravity until a floor ray (mask `0x50d`) hits. | `Pickup_CreateSimple` `0x18f348`, `Pickup_Update` `0x18e148` | Yes |
| Drop weapon mapping | 106 and 110 drop as 51. Ids 1, 69, 71, 80, 81, 83 leave no pickup. | `Pickup_CreateSimple` | No |
| Hold frames | Lift and coupling scripts stop at their own event-3 times: 531 (garage lift), 1611 (shaft lift), 548 (shuttle lift), 650/665/680 (couplings). | `Script_EventHandler` `0x1d94c0` | No |
| Script players | On every mission map, every `SP_CreateScriptPlayer` object runs the original states, triggers, channel write-back and event-3 pause. | `SP_Update` `0x1dbda8`, `SP_LoadScript` `0x1dbc08`, `SP_Activate` `0x1dc338`, `SP_UnPause` `0x1dca58` | No |

## Placement rotation (2026-12-03)

Every placement record stores its rotation twice: Euler angles (`+0x18`) and a quaternion (`+0x24`). The
quaternion is the inverse of the Euler rotation. The original builds the matrix from the Euler angles:

- World pieces: `parsemap_block_map_data_static` copies position and Euler angles only, and
  `parseentity_fixup_entity` (`0x1d00c0`) calls `View_RotTransScaleMatrix` (`0x1e4ff0`).
- Objects: `control_create_object` (`0x1344e0`) calls `View_RotTransMatrix` (`0x1e5168`) when its
  quaternion argument is null. In `parsemap_create_dynamic_objects` only `GunImp_Create`, `GT_Create` and
  one inline `Quat_QuatToMat` receive the quaternion; about seventy other creators do not.

The port used the quaternion for every mesh and collision transform, so every rotated placement was
turned the wrong way (twice its angle off: the 45 degree Double Cross garden bridge was 90 degrees out).
Gameplay code that read `euler[1]` directly (NPCs, ladders, spawns, wires) was already right.

Evidence beyond the disassembly: AI path links cross garden bridge #104 (`07000002`) along world X, which
is what the Euler rotation gives and not the quaternion. With the Euler matrix, the +Z axis of all 21
enabled cameras on `07000014`, `07000012` and `07000002` points down into its room.

`instance_transform` now uses the Euler angles. Removed because they compensated for the old matrix:
the Omega gantry fix, the keypad quaternion negation, the sentry-gun yaw negation, the Countdown console
180 degree flip, the Countdown camera sign flip and seven-yaw search, and the monitor facing test (the
original `Monitor_Activate` has none). AI volumes also take their axes from the Euler angles.

Not changed: multiplayer pickups (`pickups.cpp` `rotation_of`) still use the quaternion.

Played by the user on Night Shift and The Exchange: rotated buttons, stray computer screens in
hallways and similar placement bugs were all fixed. Other missions not played. Anything hand-tuned against a rotated object's old pose may now be off: fuse-box wire boxes,
the door-leaf pick test, searchlight base yaw, script-driven movers composed with the placement
transform, and trigger volumes on rotated placements. The counts are large: 479 rotated placements on
`07000014`, 163 on `07000005`, 154 on `0700000a`.

## Breakable glass and props (2026-12-03, uncommitted at the time of writing)

Class 32 objects, from `Break_Create` (`0x12c230`), `Break_Update` (`0x12bfd8`), `Break_ApplyDamage`
(`0x12c128`) and `Break_Kill` (`0x12b970`):

- p0 is the type (2 = glass), p1 the hit points, p2 a collision filter (not a sound).
- A hit subtracts the weapon's own damage; the object breaks when the total drops below zero. All 35 glass
  panes on Double Cross 1 and 3 have 0 hit points, so any damaging hit breaks them.
- Glass plays sound 46 and turns into shards. Other types play 1522 or 1523 (41 in 100 for 1522).
- `Break_DoBreak` (script event 10) finds objects by their world bounding sphere.

What the port did wrong: it tested impacts against a 1.5 m radius around the placement origin, but many
panes are modelled far from their origin (up to 37 m on Double Cross 3), so those never broke. Break
objects had no collision at all, so bullets and the player passed through. Damage was a flat 25, p2 was
played as a sound, and there were no shards.

Now: break objects with a collision mesh are solid for the player and for shots until broken, hits are
matched to the object's own mesh, and glass shatters into falling shards (`src/app/glass_shards.cpp`).

Port-specific choices: glass panes get a second, reversed copy of their triangles because the ray test
culls back faces and the stored panes face one way (how the original hits them from behind was not
worked out). The shard effect cuts the pane's render mesh into small triangles; the original builds its
own shatter list in `psiCreateBreakableData` (`0x117418`), not ported. An even sample of at most 140 shards
per pane collides with the world (one ray per tick each), bounces, lies flat where it stops and stays
for 20 seconds; the rest fall and fade. That is the port's choice, not read from the original.

Non-glass break objects throw debris: `Debris_Create_Loop` (`0x1ed548`) visits every third collision
triangle and calls `Debris_Create` (`0x1aaa00`) there, which spawns the surface row's debris model
(`EffectInfo` +116 hash, +120 speed, +124 spin, +129 life) at half speed along the triangle's normal,
scale 0.4 to 0.5. `Debris_Update` (`0x1aac00`) moves it, applies gravity and tumbles it, then fades it
after its life. The port does the same through `WeaponEffects::surface_debris`. Differences: the
material comes from each triangle instead of the hit that broke the object, chunks collide with the world and
moving geometry by a ray per tick and bounce until they settle (the original's landing was not read),
they shrink at the end of the 255-frame fade instead of fading in alpha, and the
random draws do not use the shared game RNG. Capped at 96 chunks per break.

Not done: on `07000001` the original also lets an NPC walking into a type-2 pane break it
(`Break_Update` subtracts 20 times the distance moved), and shooting a breakable there alerts nearby
guards (`0x138588`). Bullet impacts on ordinary walls do not throw debris chunks yet, although
`Debris_Create` is the routine they would use. Destroy objects (class 225) are unchanged.

Verified on one pane (`07000001` #121) and one pot plant (`07000002` #142) with forced breaks: ray hits
from both faces of the pane before and none after, shards drawn; 46 ceramic chips thrown from the
plant. Not played, and nothing was broken by an actual shot.

## First-person left arm (2026-12-03)

The first-person weapon skins have one arm mesh (the sleeve entity, e.g. `0x020009d0`) covering both
arms, and a skeleton with both hands: bones 1 to 18 are the left arm, 19 to 36 the right, 37 the watch,
38 and up the gun parts. The reload clips animate the left arm (PP7 reload `0x06000827`, 155 frames; the
left hand comes in from about frame 77). The port's `CharacterRenderer` had a `weapon_arm_only` option,
used only by the first-person view, that zeroed the skin weights of every root branch except the one
carrying the weapon parts. That is why the left hand never appeared. The option is removed.

Checked by screenshot with both arms drawn: PP7 idle and reload, watch laser (78), crossbow (10), SMG
(20), AIMS-20 (26), laser (51), decryptor (86). Confirmed in play by the user. Fists (weapon 1) could not be loaded in the
maps tried. The saved `--lighting original` baseline for `07000014` was regenerated because the left
hand now supports the crossbow in that frame.

Input script note: `--inputs` lines are `<tick> <hex pad word> rx ry lx ly`; the word is active-high,
`0008` is fire. Emptying the clip is the easy way to force a reload headlessly.

## Driving missions: how the original runs them (2026-12-03, survey only)

The driving game is data-driven. `DRIVING/DRIVING.SYM` (585 KB, dated 2002-10-14) lists about 12,700
C++ symbols including `SMissionManager` (92 methods), `SMissionRule`, `WTriggerManager`, `WTrigger`,
`EventManager`, `RegisterEvent` (an event id to name and constructor registry: `fgEventName`,
`fgMakeEventCallbacks`) and 223 event classes (`ESpawnVehicle`, `EObjectivePass`, `EFireEventList`,
`EControlToSpline`, `EHideInstance`, `EPlayCameraSpline`, ...), plus the AI character state machines
(`AICharacterEnemySnow::DoArming/DoAiming/DoFiring/...`).

The port parses the mission records (`MSet`, `AIEl`, `AISp`, triggers, rules, `el`, `sr`) but, in the
words of `docs/driving-missions.md`, "the `E*` event factory (id -> class) is not reversed; `Mission`
implements trigger/objective semantics functionally". Alpine Escape is `src/driving/alpine_escape.cpp`
(1,181 lines) with 19 hardcoded map instance numbers and world positions and about 134 mission-specific
references in `mission.cpp` and `session_drive.cpp`.

The symbol file's addresses do not match the shipped `DRIVING.ELF`: it is from a larger development
build (code up to about `0x383c80`; the shipped code ends near `0x32b000`). Matching the two function
lists by order and size places about 5,500 of 9,600 names, but a size match alone is not proof: it put
`RegisterEvent::ResolveEvent` on a maths routine. Treat a size-aligned address as a hint and confirm it.

What does give certain names is run-time type information, which the shipped executable keeps. Each
class has a name string (`14EFireEventList`), a type-info function that loads it, and a vtable whose
second word points at that function. 391 class names and 365 vtables were recovered this way.

### Event registry (decoded)

- `RegisterEvent::LookupEvent` is at `0x1757b8` and returns `table[id]` from `0x36fda0`: 285 constructor
  callbacks. `RegisterEvent::ResolveEvent` is at `0x1757d8`, table `0x32bc20`: 285 callbacks that turn an
  event's `sr` references into pointers. The debug name table is stripped from the shipped build.
- Each constructor callback builds one event class, identified by the vtable it installs. All 237
  registered ids are named in `src/driving/event_names.hpp` (11 `EHideInstance`, 19 `EEndMission`,
  32 `EKillObject`, 46 `EPlayerWin`, 65 `EAICommand`, 66 `EActivateAIElement`, 202 `EControlToSpline`,
  204 `EPlayCameraSpline`, ...).
- The port had treated 0xcc (204) as a player placement; it is `EPlayCameraSpline`. 0xca (202) is
  `EControlToSpline`.

### Rule types (decoded)

`SMissionRule::Instantiate` is at `0x209390` with a jump table at `0x3979a0`. The first word of a `Rule`
record selects the condition class: 0 Always, 1 Ammo, 2 Damage, 3 Death, 4 Health, 5 PIP, 6 Prog,
7 Range, 8 Speed, 9 Timer, 10 Property, 11 Collision, 12 PlayerDir, 13 Difficulty, 14 ProgCounter. The
constructors are at `0x209d60` .. `0x20aec8`; what each reads from the record is not decoded yet.

### Script dump

`nfdump <gamedir> drive-script <level>` prints a mission's triggers, rules and event lists with event
and rule names and `sr` references resolved. Counts, with no unregistered event id on any mission:

| Level | Triggers | Rules | Event lists |
|---|---|---|---|
| paris | 754 | 114 | 868 |
| alps (Alpine Escape) | 297 | 101 | 398 |
| alps2 | 324 | 80 | 404 |
| underwater | 226 | 176 | 402 |
| jungle1 | 128 | 49 | 177 |
| jungle2 | 128 | 26 | 154 |
| jungle3 | 23 | 31 | 54 |
| race | 232 | 14 | 246 |

Alpine Escape uses 60 event types. The most frequent: `EActivateAIElement` 59, `EPlaySystemAnim` 54,
`EKillAIElement` 49, `EAutoDriveSpeedChange` 47, `EWakeupSmackable` 46, `ESpawnExplosionStatic` 38,
`EAICommand` 36, `EAIElementFireOff` 35, `EPlaySoundPos` 29, `EDeactivateAIElement` 27. 62 of its 101
rules are timers.

### How a script runs (read from the shipped code)

- **Event lists.** A list is a count, then 16-byte headers `{event id, length, offset to the record}`.
  `WTrigger::FireEvents` (`0x22c890`) and `SMissionRule::RunEvents` (`0x2095f8`) walk the headers and call
  the id's constructor callback with the record. Before a list runs they clear and fill a 100-byte
  firing context at `0x32e708`: +0 the instance that hit the trigger, +16 the trigger's position and
  radius, +48 the trigger, +56 and +60 two caller arguments, +68 onward the player's state.
- **Events act when destroyed.** The callback only constructs the event into a queue; the action is in
  the destructor (`EHideInstance`'s destructor at `0x14f168` sets bit 0 of the instance's flag byte).
- **Triggers.** The halfword at +18 holds bit 0 = enabled and bit 1 = disable after firing.
- **Rules.** `SMissionRule` (`0x209318`) reads three flags from word 1 (bit 0 enabled, bit 1 once, bit 2
  negated), the stage from word 2 (`0xffffffff` = any; alps uses stages 1 to 28, matching its
  `ECallStage` / `EChangeStage` values) and the event list from word 3. `DoRule` (`0x2096d0`): an enabled
  rule runs its list when its test result differs from the negate flag, and a once rule then disables
  itself.
- **Timer rule.** `SRuleTimer` (`0x20a858`, test `0x20a940`) reads timer index, direction and seconds. It
  fires when the timer's time crosses the threshold: rising past it when direction is non-zero, falling
  below it when zero. Timers live in the mission manager, 24 bytes each from +336.
- **Rule targets.** Rules about an object build an `SMissionRuleTarget(kind, reference)` (`0x209738`);
  kind 4 carries a reference (an AI element in every alps use).

### Argument layouts (decoded)

`src/driving/event_names.hpp` holds, for all 237 events, the field layout of the record (integer, float
or reference per 4-byte word, read from how the constructor callback loads it and which fields the
resolve callback fixes up), whether the event also reads the firing context, and the constructor's
parameter types from the symbol file. For 144 events the complete signature has the same number of
parameters as the record has fields; the 11 complete signatures that differ are all events that take
extra arguments from the firing context. The rest have signatures cut at 63 characters.

Field layouts for the 15 rule types were read the same way and the dump prints them.

Not done: what each field means beyond its type (for example `EPlaySoundPos`'s three trailing numbers,
or the comparison and value words of `SRuleHealth` and `SRuleProgCounter`), the other trigger flag
bits, and an interpreter. Some second references of `EActivateAIElement` print as unresolved `sr#N`.
The earlier oddity is explained: the alps rules that point at empty event lists are disabled rules.

### Script runtime (first slice, not connected to the game)

`src/driving/script_runtime.{hpp,cpp}` runs a mission's script as the original does: `fire_trigger`,
`tick` (timers, `ProcessRules`, then the event queue), with a `Host` interface for everything the game
must do. It executes stage, timer, counter and trigger-enable events itself and hands the rest to the
host with decoded arguments. What it models, each read from the shipped code:

- Mission manager (singleton pointer at `0x33a024`): current stage +12 and pending stage +16, both 0 at
  start; rule lists at +32 (every stage) and +36 + 4 x stage; timers at +336 (24 bytes each); 64 counters
  at +996 with thresholds at +1252; running flag at +844.
- `ProcessRules` (`0x206340`): every-stage rules, then the current stage's, then the pending stage takes
  effect. `CallStage` (`0x206310`) runs another stage's rules once, immediately. `ChangeStage`
  (`0x206338`) only sets the pending stage.
- Timers (`0x209bf0` set, `0x209c08` start, `0x209c38` stop, `0x209c88` read): start has no effect on a
  running timer; the start argument is a scale (+1 up, -1 down).
- Counters: `SetMagicCounter` (`0x206ad0`) stores value - 1 then increments; `IncMagicCounter`
  (`0x206990`) raises the programmer event of the counter's number at its threshold, and counters 12 and
  14 raise events 12/13 and 14/15/16 by value.
- Rule tests implemented: Always, Death (health == 0), Health and Timer (crossing a threshold, compared
  with the previous value), Prog, ProgCounter (==, >, <, any bit, no bit), Property (asked of the host).
  Not implemented: Ammo, Damage, PIP, Range, Speed, Collision, PlayerDir, Difficulty.
- Event timing: of 237 events, 217 act when the queue drains, 7 act in their constructor
  (`EChangeStage`, `EStartTimer`, `EStopTimer` among them), `ESetTimer` does both, 12 do nothing in
  either. `event_names.hpp` records this per event.

Approximations: time is kept in seconds, not ticks, so a threshold is crossed up to one tick late;
`ESetTimer` does not add the original's extra tick; the queue is drained after each trigger and each
tick, where the original's exact drain point in the frame was not located. Trigger volume tests are not
in the runtime yet (the caller decides when to fire a trigger).

`nfdump <gamedir> drive-run <level> <trigger> [seconds]` runs it with no game attached. Alpine Escape
starts from trigger 215 (its list `el#216`: stream `garagedeux`, hand control to the CPU, start timer 1,
change to stage 1, add objective 2900).

### Alpine Escape opening: script versus the hand-written mission

From `drive-run alps 215 120`, stage 1 is a 45-second garage sequence on timer 1:

| Time | Script |
|---|---|
| 2 s | door animation; klaxon loop |
| 4.2 s | guard chatter sound |
| 5 s, then every 5 s | timer beep |
| 5, 8, 15, 19, 24.5, 30, 35, 40 s | activate AI elements 6, 7, 10, 15, 8, 14, 16, 13 |
| 12.3 s | gondola throttle change and sound |
| 24.5, 33, 40, 42 s | more door animations |
| 45 s | auto-drive speed 0.8; revert the player-car audio mix |

`alpine_escape.cpp` instead makes guards appear at 3.0, 4.2, 5.0, 10, 12, 13, 16 and 18 seconds at
hardcoded positions. 3.0 s is a disabled rule and 4.2 s is a sound cue in the script.

### Alpine Escape garage now runs from the script (2026-12-03, uncommitted, not yet played)

A fresh start (`--drive alps`, garage checkpoint) builds a `ScriptRuntime` in `AlpineEscape`, fires the two
triggers on the spawn point (214 `EStartMission`, 215 the opening list) and ticks the script until the sled
is clear of the garage. Checkpoint starts keep the old staged opening.

Handled by the game (`AlpineEscape::event`):

- `EActivateAIElement` / `EDeactivateAIElement` / `EKillAIElement` on soldiers. **AIEl records of kind 0 are
  the soldiers on foot** (the port had treated them as empty slots). Each one is created dormant at its
  placed position. The three hand-placed garage guards are gone on this path.
- `EPlaySystemAnim` on an instance: opens that garage shutter. The reference ends in the instance's byte
  offset; offset / 64 is the instance number (214464 -> 3351, the first shutter; 214272 -> 3348, the exit).
  Shutters 3351, 3352, 3350 open at 2, 24.5, 33 s and 3349, 3348, 3347 together at 42 s.
- `EPlaySoundPos`: plays the named sound at the trigger's position from the bank the script names.
- `EAutoDriveSpeedChange(0.8)` at 45 s releases the sled. The garage stand is now 45 s, not 5.5 to 11 s.

Verified headlessly: event times match `drive-run alps 215`, soldiers appear at their placed positions,
later stages still run, checkpoint starts and other driving levels unchanged.

Inferred or missing, in order of how much they matter:

- **Soldier behaviour and damage are still the port's**: they stand and fire with the old hand-tuned
  numbers. Eight of them over 45 s nearly kill a player who never shoots back. The original's soldier AI,
  accuracy (`EAIElementSetAccuracy`) and damage are not decoded.
- **Sound names**: the script says `SFX_timerbeep`, the bank index says `SFX_sno_timerbeep.ptc`
  (`SFX_pc2_sg1_g13`, `SFX_Guard_chatter_SoldA5` likewise). `EaIndex::lookup_untagged` drops the segment
  after `SFX_`; all ten names in the opening resolve this way. The original's lookup was not disassembled.
  The mixer already had a one-off for the same pattern (`SFX_iceskidfront` -> `SFX_alp_iceskidFront`).
- The first beep (5 s) names bank `snox/g3_snowmb.bnk`, which does not exist (typo on the disc), so it is
  silent here. Unknown whether the original plays it.
- The looping klaxon (`EPlaySoundPos` fourth argument 1) is skipped: no looping positional voices yet.
- `EPlaySystemAnim(17, 8, ...)` is taken to mean "open"; the animation ids and the shutter rise times are
  not read from data. Instance 3355 (40 s, with `SFX_dooropen`) is a door the port does not animate.
- Not handled yet: `EStreamEvent("NIS", "garagedeux")`, audio mixes, `EDisablePowerUp`, objectives,
  `ESetAutoDriveCamOn`, the gondola throttle.
- (Superseded below: triggers now fire from the sled's position.)

### How triggers fire (read from the shipped code) and the whole Alpine course on the script

`WTriggerManager`'s per-frame driver is `0x22f0c0`. It runs four passes over four object tables, each with
its own test, and every pass shares one gate (`0x22d4b4`): enabled (`0x1`), not `0x2000`, and the trigger's
type bits match the object's class. Flag bits are in the halfword at +0x12; the shape is the byte at +0x11.

| Pass | Function / test | Type bits | Test |
|---|---|---|---|
| vehicles | `0x22d240` / `0x22eb28` | `0x4`, `0x8`, `0x40` by object class | by shape, below |
| second table (characters?) | `0x22dae8` / `0x22eec0` | `0x10`, `0x8`, `0x40`, `0x80` | cylinder only |
| third table | `0x22d5a8` | `0x200` | cylinder with the object's own radius |
| segments (shots?) | `0x22def0` / `0x22e3a0` | `0xC0` player, `0x40` others | previous-to-current segment against the shape |

Vehicle test, with R the vehicle's radius: shape 2 is a sphere (3D distance < R + radius); shape 3 an upright
cylinder (XZ distance < R + radius, and vertical overlap with `pos.y .. pos.y + height`); shape 1 passes the
same XZ pre-check, then box against box. The trigger box has its base at `pos`, axes right / up / forward
and full width +0x2C, height +0x14, depth +0x3C. Bit `0x800` also requires motion along `forward`.
Fire-once (`0x2`) clears the enabled bit inside `FireEvents`. There is no edge detection: a trigger that is
not fire-once fires every frame while touched (seen in the trace as runs of repeated events). At load,
`0x22cd30` fires every trigger whose list contains `EStartMission`.

`ScriptRuntime::start` and `ScriptRuntime::touch` implement the load pass and the vehicle pass.
`AlpineEscape` offers the sled to the triggers every tick as type `0x4` and now runs the script for the
whole mission, alongside the hand-written stage machine. Verified with a traced, undamaged run: the
hand-written route crosses the real triggers and the script moves through stages 1, 13, 2, 3 and 14 up to
the gate.

Now from the script on a fresh start:

- **All soldiers on foot.** Every hand-placed foot guard is gone (the five outside the garage and the
  three at the gate had no counterpart in the data). The script wakes the hill-shack pair (17, 18), four by
  the yard (31 to 35), two in the forest (27, 28), four at the gate, then timed reinforcements during the
  gate hold (12, 61, 23, 41, 42), each announced by a positional sound.
- `EAIElementFireOff` / `EAIElementFireOn` (soldiers hold fire during cuts) and `EPlayerSetImmunity`.
- Positional sounds all along the course.

Inferred or missing:

- Type bit `0x4` = the player's vehicle is inferred (225 of 297 triggers carry it). Which object tables the
  other passes walk is not determined.
- The sled's trigger radius (1.5) and box are the port's; the original reads them from physics data.
- **Shots do not fire triggers yet** (the segment pass). The grate is a pair: trigger 123 (shot: 20000
  points, disables 124) and trigger 124 (driven into: `EDamagePlayer(800)`, disables 123).
  `EDamagePlayer` is not applied because the player's health scale is not decoded.
- Vehicles (kind-1 AI elements: sleds, the van, the helicopter), `EAICommand`, `ESpawnExplosionStatic`,
  camera splines, `EControlToSpline`, auto-drive speed, power-ups, objectives, score and win/lose still
  come from the hand-written stages. Explosions were left out on purpose so they do not double up.
- **Balance is unknown.** Soldier damage is the port's old tuning applied to the script's real head count.
  A player who never fires survives the garage and the run, and dies about 10 s after reaching the gate.
- Checkpoint starts still use the staged waves: the script's state at a checkpoint cannot be rebuilt yet.

### Sled speed, cuts and soldier fire from the script (2026-12-03, uncommitted, not yet played)

Read from the shipped code:

- `EAutoDriveSpeedChange(f)` (`0x1482f8`) writes one float on the player's AI driver. Each frame the driver's
  target speed is `f` times the speed stored on the road segment under it (`rs` record +76: 6 to 30 in this
  level, 25 on most of it). The driver follows the road network with a lookahead and a proportional
  throttle/brake; acceleration comes from vehicle physics, which is not decoded.
- `rs` records join two `rn` nodes (word +12, low and high halves); all 330 lengths match the node distances.
- `ESetAutoDriveCamOn(yaw, pitch)` / `...OnMovie` give the gunner's starting view in degrees: 180 (over the
  tail) after the first two cuts, 0 (ahead) after the head-on and gate cuts.
- `EPlayCameraSpline(spline, blend, delay, fov)`: delay is in 60ths of a second, the last number is a field
  of view (default 33), not a frame rate. `EEndCameraAnim` returns to the normal camera.
- The script's splines (`AISp`, 112-byte records, name at +68) are the level's named paths. The port's staged
  cuts already used the same paths: `path_BombCamera`, `path_CollisionSnowMobile` with
  `path_CollisionCamera1/2`, `path_ChickenCamera`, `path_GateCamera`.
- `ELetterBoxOn/Off(a)`: 0 slides the bars over 30 frames, non-zero is instant.
- `EControlToSpline` plays a vehicle along a spline as a keyed animation; `EEndControlToSpline` leaves it in
  player-control state, so scripts follow it with `EControlToCPU`.
- **Player health is 8000** in this mission (`MSet` chunk +640, scaled 100 / 95 / 90 % by difficulty).
  `EDamagePlayer(800)` is therefore 10 %.
- **Foot soldiers** (`AICharacterEnemyGround`): fire once every 60 ticks when within range (75, doubled for
  range classes 2 and 4) and allowed to fire. Each shot rolls against the element's accuracy (AIEl +0x68: 0,
  3, 60 or 70 here, plus 0 / 12 / 25 by difficulty); a failed roll deviates the aim by up to 0.03 rad and can
  still hit. A hit is 10 points times the element's modifier (+0x64). Soldier health is AIEl +0x4C (75, 150
  or 300). The snowmobile gun's table entry reads 30 a hit.

In the port now, on a fresh start:

- Sled target speed = script factor times the segment speed, so the pace varies as authored (a crawl past
  the yard soldiers, full speed before the road cut, a halt one second before the head-on cut).
- The head-on and gate cuts start when the script plays their camera and end on `EEndCameraAnim`. The
  staged positions, moved a little further on, remain as a backstop.
- The gunner's view after each cut comes from the script.
- Script soldiers use the fire interval, range, accuracy roll, damage and health above. An idle player now
  reaches the gate hold with most of their health.

Inferred or missing:

- Shots per fire animation are not decoded; one shot per second is assumed, so real damage may be higher.
- The difficulty accuracy boost is not applied (the driving session's difficulty is not passed in).
- Whether a deviated shot lands is tested against the port's sled box.
- The port keeps its own acceleration (8 and 9 units per second squared) and its own path following.
- A scripted halt is honoured on the open course only; in the staged cuts and after the gate the staged
  speed is used, and a halt longer than five seconds is overridden so the sled cannot stall.
- The bomb cut, the road cut (`EControlToSpline`), the bridge, chalet and cave sequences are still staged.
  Letterbox bars, camera blend, delay and field of view are not applied.
- Fixed after a playtest (2026-12-03): the garage's explosion was heard twice (staged sound plus the
  script's `SFX_hugeexp`). The garage now detonates when the script plays that sound, about five seconds
  after leaving, seen over the tail; the staged cut shows only the timer. Soldiers at the side shutters
  could not be hit because shots crossing the garage wall were only allowed through the main shutter's bay;
  now only the main leaf blocks. Hits on soldiers are tested against the whole standing figure, not a spot
  on the chest. With fire held and the gun swept, 9 of the 10 garage soldiers die (14 was not reached).
- Script soldiers do not move or play a firing animation; left for the engine unification.
- **Authored prop animation.** `EPlaySystemAnim(type, 8, instance, ps)` plays an article's key tracks on a
  placed instance. In an article, each part (`as`, word +8) names an `an` record, which names an `aq` key
  track: 32-byte frames of quaternion then position, in article space, frame 0 being the bind pose. `an`
  word +8 is the frame count and the top byte of word +12 the rate (15 per second here). The garage
  explosion (`NOBG_Garage_Explode`) is 32 pieces on 51-frame tracks, played by the script on instances 3344
  and 3345 with the explosion sound; the port had been tossing the pieces with made-up motion and now plays
  the tracks and holds the last frame as the wreck. The fireball is still the port's particle burst.
  Other articles with tracks that are still faked or static: `NOBG_garage_rollup01` (the shutters, 8 tracks
  of 16 frames), `LookOutTowerExplosion` (62), `NOED_s1shack02` (29, the hill shack), `ammo_shack` (20),
  `Castle_Door_Left/Right` (the gate), `explodingbarrel`, `falling_gondola`, the smashable fences and crates.
  The bridge and chalet rails already used theirs.
- The shutters are a blended material and wrote no depth, so yard cars drew over them; they are now drawn
  after the cars and soldiers. Lamp glows still show through a closed shutter.
- `EDamagePlayer` is still not applied (the grate needs the shot pass first). `EPlayerLose` / `EPlayerWin`
  are not handled; the gate stage's 30-second rule calls stage 20.

## Done, but simplified or inferred

- **Fuse boxes outside Countdown.** The original (`FuseBox_Create` `0x1b0448`, `FuseBox_Update`
  `0x1adfe8`) plays script p0, which registers wires into two groups. Cutting every wire of group 0 sets
  p1 and p3; group 1 sets p2 and p4; cutting a group-1 wire when p2 is 0 hurts the player for 5 and
  cancels p3. Only the Countdown cabinet (script `0x06000a1b`) has its wire positions modelled. On The
  Exchange (`07000006` #747, `07000008` #219) any laser hit on the box counts as group 0, with no
  wrong-wire shock.
- **Section handoff.** Five sections end on an objective nothing in the map completes, and the next
  section's opening objective waits on that channel: Night Shift 75, Chain Reaction 35, Phoenix Fire 77
  and 74, Countdown 142. Leaving through the load point now sets it, derived from mission data. The
  original routine that sets these channels was not found, so this is an inference that reproduces the
  five old patches.
- **Doors can re-lock.** The original removes a door's lock for good once it releases (`Door_Update`
  writes 0 to the lock channel field). The port keeps the lock so existing mission code that re-locks
  doors still works.
- **Drops tip flat.** The original keeps the hand's orientation all the way down. The port turns the
  thinnest side to face up while falling.
- **Timed event 3.** With a non-zero argument the event stores `arg - 1` in the pause field. Now read
  in the code: `Script_Update` (`0x1da9c4`) returns early while the field is non-zero and counts a
  positive value down by one per call. Only the generic path honours it; elsewhere it is still ignored.

## Not done

- **Generic script hold (audit item 6): started, one map at a time.** See "Script-player state
  machine" below. The generic path is on for `07000002` (played and confirmed) and `07000003` (not yet played).
  Every other map still uses the special cases, and none of them has been deleted.
- **One-sided door (door p10).** One door on `07000003`. `Door_Activate` plays the locked sound from the
  wrong side until the door has been opened once from the right side. The facing axis was not worked out.
- **Multiplayer drops.** Still snap to a floor within 1 m with no rotation. Left alone because bots and
  network sync read those positions.
- **Drops on lifts.** A settled drop does not ride moving geometry.
- **Audit items 7 to 12**, in the audit's order:
  7. Destroy_Create params are general (p2 blast power, p5 radius x0.01, p6 delay; p4 is an impact
     filter, not a sound). Currently applied by instance-index lists on Countdown.
  8. Redundant level gates where class and params already select the object.
  9. One channel store instead of two. `SpSystem` and `SpObjects` each hold a copy and a "sticky import"
     writes one back into the other every tick, which is why clearing a channel does not hold and why
     the per-level "transient channel" lists exist.
  10. One path for script-driven solids and script-entity kinds (Break / Destroy / Touch in any script).
  11. Sensor (camera) semantics: p4 as a disable channel everywhere, one lens orientation.
  12. NPCs carried by moving geometry the way the player is.
- **`exitq_m2.cpp`** in the repo root is a tracked one-off probe tool.

## Script-player state machine (2026-12-04, `07000002` played and confirmed)

Audit item 6. The original runs every `SP_CreateScriptPlayer` object (class 217) through one state
machine. The port had about twenty special cases instead. The state machine is now ported and runs on
every mission map. It was brought in behind a per-map switch, which was deleted with the old code on
2026-12-07 (see "Old script-player path deleted").

### Read from the shipped code

`SP_CreateScriptPlayer` (`0x1db9a8`) copies the placement params into `SCRIPTPLAYER`:

| Param | Field | Meaning |
|---|---|---|
| 0, 1 | +28, +32 | Two script hashes. The second is optional. |
| 2, 3 | +38, +40 | Mode of each script: 1 play at once, 8 loop, 0 load on the first trigger, anything else (64 in the data) run frame 0 and wait. |
| 4 | +53 | Non-zero: the object is removed when the first play ends. |
| 5 | +46 | Trigger mask: 1 channel is on, 2 a bullet hit one of the script's objects, 4 Action, 8 and 16 touch by object classes 3 and 2 (no placed player uses 8 or 16). |
| 6 | +48 | Channel. Cleared at creation. |
| 7 | +20 | Hit damage that releases a hold. |
| 8 | +55 | If set, only a bullet with this id counts as a shot. |
| 9 | +50 | Enable channel. While it is off `SP_Update` does nothing at all. |
| 10 | info +148 | Translation scale, x0.01. |

`SP_Update` (`0x1dbda8`) each frame: `Script_Update`, gather hits (`SP_Hit` `0x1dc470`), then by state
(`+36`, jump table at `0x3057f0`):

| State | Meaning | On a trigger, or when the script ends |
|---|---|---|
| 7 | Mode 1, not loaded yet | Loads and plays on the first update (state 2). |
| 0 | Mode 0, not loaded | Trigger: load, play, state 2. If the player is dead or the mission is over the object goes to state 5 instead. |
| 1 | Posed at frame 0 | Trigger: play, state 2, channel written 1. |
| 2 | First play | While the channel is on and mask bit 1 is set, `SP_UnPause` every frame. At the end: state 5 if param 4, else swap to the other script if there is one, state 3. |
| 3 | Played once | Trigger: play, state 4, channel written 0. |
| 4 | Second play | At the end: swap to the other script if there is one, state 1. |
| 6 | Looping (mode 8), or mask 0 | Trigger: unpause; if there is another script, stop this one and play that (state 2). |
| 5 | Removed | Object deleted. |

- A trigger is `(hits & mask) != 0`. Action counts through `+44`, which `SP_Activate` and `SP_UnPause`
  set. After a trigger in state 1 or 3 there is a five-update lockout (`+52`).
- Event 3 writes `arg0 - 1` to the pause field `SCRIPTINFO+156` (`0x1d95b8`): -1 with no argument.
  `Script_Update` does nothing while it is non-zero. `Script_Play` and `Script_Set2Start` do not clear it;
  only `Script_Load`, `SP_UnPause`, `SP_Activate` and state 6 do. `Script_FFwd` sets `+2741` bit 0, which
  makes event 3 do nothing while a scene is skipped.
- Release by damage: only while held and only with a threshold. `SP_GetHitDamage` (`0x1dc5f8`) sums
  `Collide_GetDamageNObjects` over the script's objects; at the threshold `SP_UnPause` runs and the
  threshold is subtracted.
- `SP_Activate` passes Action on to an owning switch or `GT` object first. A `Switch_Create` script is
  therefore a script player owned by the switch. `Switch_Create` was not read, so those stay on the old
  path on every map.

### In the port

- `CutscenePlayer::set_generic_holds` turns on the pause field. Playback stops on the exact frame of an
  event 3, and `finish()` ignores holds like `Script_FFwd`.
- `MissionSystem::update_script_player` is `SP_Update`; `load_script_player` is `SP_LoadScript`.
  `SpObjects::activate_at` already applied `SP_Activate`'s tests.

Inferred or different from the original:

- The update runs at each of the three points per tick where the old code started scripts, not once
  per frame, so a chained scene still starts before the player is released. The lockout is counted in
  ticks, which is ten frames at 30 Hz.
- "Script ended" is the port's `playing()`, which lets a script that does not lock the player run 60
  frames past its end.
- State 0's "mission is over" test reads `Mission_Status() > 1`; mapped to the port's Failed and Done.
- Shots and hit damage come from weapon impacts on the script's solids, with the weapon id as the bullet
  id and the weapon's damage as the amount. Written but never exercised: `07000002` has neither.
- Not ported: the channel clear at creation, the streamed-load wait in state 0 (`isLoadable`), the
  skip-button test in state 2 (the port has its own cutscene skip), touch triggers (mask 8 and 16), holds
  inside sub-scripts.

### Census, and what stands in for each hold today

155 event-3 commands in 90 scripts across the mission bins (148 holds and 7 timed waits). "Reachable"
counts event-3 commands in scripts that a placed script player or switch on that map names, once per
object that names them. `0600006f`, the wall
switch script (holds at 0 and 6), is in every bin but placed only on `09`, `0a` and `14`.

| Map | Players + switch scripts | Holds in bin | Reachable holds | Special cases standing in |
|---|---|---|---|---|
| `07000002` | 2 | 2 | 0 | none (generic path on) |
| `07000003` | 3 | 2 | 0 | none (generic path on); the old path used `preload` for the dragon |
| `07000005` | 6 | 2 | 0 | none (generic path on) |
| `07000006` | 4 | 2 | 0 | none (generic path on); the old path never played the radio's scripts |
| `07000007` | 3 | 2 | 0 | none (generic path on); the old path posed the urn but could never start it |
| `07000008` | 6 | 2 | 0 | none (generic path on); the old path never ran the guard-room lights' second script |
| `07000015` | 0 | 2 | 0 | none, no script players (generic path on) |
| `07000001` | 3 | 3 | 0 | none (generic path on); the old path used `preload` for the fax machine and ignored its second script |
| `07000004` | 2 | 3 | 0 | none (generic path on) |
| `07000011` | 2 | 3 | 1 | generic path on; the old path played `060008c0` once on its channel with the hold ignored |
| `07000014` | 15 + 2 | 3 | 4 | generic path on, switches included; hatch Action box (`06000a3b`) kept |
| `0700000c` | 2 | 6 + 1 timed | 0 | none placed (`060008bc` is Omega's alternate track); generic path on |
| `0700004a` | 4 | 7 | 1 | generic path on; the old path held the lift at `first_hold()` until the charge was disarmed |
| `07000016` | 15 + 1 | 7 + 1 timed | 11 | generic path on; the old path staged `0600090a` and `060009e9`, paused the shuttle lift in the tick loop and never played `0600090c` |
| `0700000d` | 3 | 8 | 1 | generic path on; the old path played `060009ef` once on its channel with the hold ignored |
| `07000013` | 2 | 8 | 2 | generic path on; the old path used `preload` + `latch_on_action` for `06000959` and ignored both holds |
| `07000009` | 3 + 12 | 10 | 30 | generic path on; the old path staged the garage lifts and ran them with `tick_to_hold`, and stopped the laser console at frame 31 |
| `0700000a` | 5 + 9 | 10 | 20 | generic path on; the old path stopped the laser console at frame 31 and kept the Q-Worm players back by rule |
| `07000012` | 4 | 11 | 5 | generic path on; the old path posed `06000530` and could never start it |
| `0700000b` | 10 + 1 | 12 + 2 timed | 8 | generic path on; the old path used a "mode 1 waits for its channel" rule and never looped `06000048` |
| `0700001b` | 74 | 43 + 3 timed | 54 on 37 players | generic path on, couplings and missiles included; the old path ran the couplings from the missile code and staged `06000818`, `060007fd`, `06000928`, `06000a31` |

### First map: `07000002`

Two script players, both now on the generic path:

1. Placement 400, `06000084`: mode 1, mask 0, removed after. The opening scene.
2. Placement 399, `0600007f`: mode 0, mask 1, channel 53, removed after. Loads and plays when channel 53
   comes on.

Neither script has an event 3, so no hold fires on this map; what it exercises is load, trigger and
removal. Nothing was deleted: this map had no special cases of its own.

Checked headlessly:

- `nfgame 07000002.bin --sp`, 2500 idle frames, and 3000 frames with `--channel 53=1`: movement traces
  are byte-identical to the committed build; the logs differ only in the wording of one line.
- All 21 mission maps, 1500 idle frames each: logs and traces identical to the committed build.
- The pause field on real scripts, in a scratch harness: `060009fb` stops at 1, `0600066d` at 0 and 59,
  `060007ea` at 650, 665 and 680, the looping `060008c0` stops at 0 after each lap, `060008bc` waits its
  timed count, and `finish()` runs through every hold.
- `NF_SP_GENERIC=all` on every map for 900 idle frames: no crash. Behaviour there was not compared.

Played by the user on 2026-12-04: `07000002` confirmed correct on the generic path.

Not checked: Action and shot triggers, the damage release, checkpoints and cutscene
skip on a generic map.

### Second map: `07000003`

Three script players, all now on the generic path:

1. Placement 110, `06000563` on the `masterarea_dragon` model: mode 64, mask 4 (Action), removed after.
   Posed at frame 0 at load; Action at the dragon plays it. First use of the Action trigger and of the
   "pose and wait" load on a generic map.
2. Placement 475, `06000080`: mode 0, mask 1, channel 54, removed after. Loads and plays when channel 54
   comes on.
3. Placement 109, `06000563` again: mode 0, mask 4, placed at the world origin on the wedge model. Action
   there would load and play it. Probably out of reach; the old path treated it the same way.

No script here has an event 3. Checked headlessly: 3000 idle frames, and 3000 frames with `--channel 54=1`,
give movement traces byte-identical to the committed build (one log line differs in wording). The Action
trigger at the dragon was not exercised headlessly.

Played by the user on 2026-12-04: `07000003` replayed and reported as looking good on the generic
path.

### Third map: `07000004`

Two script players, both now on the generic path, the same shapes as on `07000002`:

1. Placement 3, `06000083`: mode 1, mask 0, removed after. Plays at once when the map starts.
2. Placement 2, `06000082`: mode 0, mask 1, channel 56, removed after. Loads and plays when channel 56
   comes on; the map turns that channel on by itself within the first 3000 idle frames.

Neither script has an event 3, and this map had no special cases of its own. Checked headlessly: 3000
idle frames, and 3000 frames with `--channel 56=1`, give movement traces byte-identical to the build from
before the generic path (one log line differs in wording); `02`, `03`, `05` and `14` re-run the same way
are also identical.

### Fourth map: `07000001`

Three script players, all now on the generic path:

1. Placement 277, `06000087`: mode 1, mask 0, removed after. Plays at once when the map starts.
2. Placement 276, `06000086`: mode 0, mask 1, channel 51, removed after. Loads and plays when channel 51
   comes on.
3. Placement 79, the radio-room fax machine, `06000016` then `06000017`: modes 64 and 8, mask 4 (Action),
   not removed. Posed at frame 0 at load. Action plays `06000016` once; when it ends the player swaps to
   `06000017`, which loops from then on (state 3). A second Action moves it to state 4 and the loop
   carries on; a loop never ends, so it stays there. This is the first two-script player on a generic
   map, and the one behaviour change here: the old path never read the second script, so the fax
   machine stopped after `06000016`.

No script here has an event 3. Checked headlessly: 3000 idle frames, and 3000 frames with `--channel 51=1`,
give movement traces byte-identical to the build from before the generic path (one log line differs in
wording); `02`, `04`, `05` and `1b` re-run the same way are also identical. The fax machine was driven
with a temporary hook (since removed) that requested Action at frames 600, 1200 and 1800: states went
1, 2, 3, 4 as above. `06000016` (91 frames) was counted as playing until frame 151, so the loop starts
about a second late; that is the port's `playing()` running 60 frames long, noted above.

Played by the user on 2026-12-05: the fax machine and the channel-51 scene work on the generic path. Seen
during the channel-51 scene, and there before this change: the NPCs have no guns in their hands. Not
investigated here.

### Fifth map: `07000005`

Six script players, all now on the generic path:

1. Placement 37, `06000a22`: mode 1, mask 0, removed after. The opening scene.
2. Placement 38, `060008c8`: mode 0, mask 1, channel 92, removed after.
3. Placement 298, `06000994`: mode 0, mask 1, channel 67, removed after.
4. Placement 320 (`ScriptPlayer_EndLevel`), `06000a23`: mode 64, mask 1, channel 101, removed after. Posed
   at load, plays when channel 101 comes on. First posed player on a channel trigger.
5. Placement 284, `06000952`: mode 0, mask 1, channel 190, not removed. Channel 190 is what the twelve
   `PlungeTrigger` boxes turn on, so this is the fall scene. First channel player that is kept: after
   its one play it goes to state 3, and while channel 190 is still on that trigger turns the channel
   back off (state 4, then state 1). It does not replay: `Script_Play` (0x1db588) sets the playing bit
   but leaves the ended bit that `Script_IsPlaying` (0x1db630) tests, and only `SP_LoadScript` rewinds,
   which a one-script player never reaches again. The old path left channel 190 on.
6. Placement 71, `06000074`: mode 0, mask 1, channel 125. The script is in no loaded bank ("missing" in
   the log, on both paths), so nothing plays.

No script here has an event 3, and this map had no special cases of its own. Checked headlessly: 3000
idle frames, and 3000 frames with each of channels 92, 190, 67, 101 and 125 preset, give movement traces
byte-identical to the build from before the generic path. The logs differ in the wording of one line
per started script and, with channel 190 preset, in the new `ch 190 = 0` at frame 101. `01`, `04`, `06`
and `16` re-run idle are also identical.

#### The fall scene and channel 98

Seen by the user on 2026-12-05: after the fall scene the camera went back to first person, Bond fell
past the hurt volumes, "died" and kept falling through the map under the blood wipe.

Read in the original:

- `06000952` (100 frames) locks the player and the drones (events 4 and 5) and sets channel 98 at frame
  93 (event 13).
- `Mission_Update` (0x182c60), state 1: channel 98 on gives `Music_Event(6, 1)`, mission state 3 and
  `Player_SetHealth(0)`; state 3 on the next update sets the level to load to `07000048` with result 3.
  `Player_HandleDeath` (0x190bb0) is the other writer of channel 98, after the death animation.
- `Script_IsDeathNIS` (0x1dae60) names `06000952`, `0600098a` and `06000991`. For those `SP_Update` does
  not let the skip button fast-forward, `Script_Update` leaves out the fade over the last 20 frames, and
  `Script_Play` calls `Music_Event(6, 1)`.

Ported in `MissionSystem` (`src/game/mission.cpp`), on every map: channel 98 on while playing fails the
mission at once (label `04000034`, music event 6) with no timer, and while channel 98 is on no script
is ticked, so the fall scene keeps its camera and its lock on Bond. The freeze is inferred, not read.
Not ported: `Player_SetHealth(0)`, the skip and fade exceptions, the music event in `Script_Play` (the
channel-98 one arrives 93 frames later), and the port's own death path does not set channel 98. The
session still waits its usual three seconds before the end-mission page.

Checked headlessly: `07000005` with `--channel 190=1` fails at frame 93 with Bond still at his spawn;
all 21 mission maps idle for 1500 frames give the same movement traces as before the change.
`0600098a` and `06000991` were not looked at.

Played by the user on 2026-12-05: `07000004`, `07000005` and the fall reported as looking good.

### Sixth map: `07000008`

Six script players, all now on the generic path:

1. Placement 221 (`ScriptPlayer_GuardRoomLights`), `060008d7` then `060008d8`: modes 8 and 1, mask 1,
   channel 137, removed after. `060008d7` (59 frames) loops from the moment the map loads (state 6);
   channel 137 stops it and plays `060008d8` (149 frames) once, then the player is removed. This is the
   behaviour change on this map and the first use of state 6 with a second script: the old path waited
   for channel 137, then played `060008d7`, and never read `060008d8`.
2. Placement 286 (`ScriptPlayer_SafePickUps`), `060009e2`: mode 64, mask 1, channel 136, removed after.
3. Placement 294, `06000077`: mode 0, mask 1, channel 73, removed after.
4. Placement 296, `06000078`: mode 0, mask 1, channel 83, removed after.
5. Placement 295 (`ScriptPlayer_CableCar`), `0600004c`: mode 64, mask 1, channel 1, removed after.
6. Placement 307 (`ScriptPlayer_Plunge`), `06000991`: mode 0, mask 1, channel 124, not removed. The fall
   scene of this map; it sets channel 98 at frame 89, so it ends the mission as on `07000005`.

No script here has an event 3. Checked headlessly, 3000 frames each, idle and with each of channels 137,
136, 73, 1 and 83 preset: movement traces byte-identical to the build from before the generic path; the
logs differ in wording and in the new `060008d7` at load and `060008d8` on channel 137. With channel
124 preset the mission now fails at frame 89 (the channel-98 change), where the old build ran on. `02`,
`05` and `0d` re-run idle are identical.

Played by the user on 2026-12-05: works, except that Zoe stands in a T-pose in the cable car. That is
the same on the old path (`NF_SP_GENERIC=none`): she is a placed NPC that `update_script_models` pins to
the gondola deck with `riding_scripted_platform` from frame 0, after which `DroneSystem` only calls
`anim_update` for her, so no state ever requests an animation (`cur_anim` 0, no script, state 88 for the
whole run on both paths). Not fixed here.

### Seventh map: `07000007`

Three script players, all now on the generic path:

1. Placement 312 (`OBJECT_UrnBreak`, at 49.3, 43.0, -53.5), `0600007a` (23 frames): mode 64, mask 2
   (bullet hit), removed after. Posed at load; a bullet that hits the urn plays the break. First shot
   trigger on a generic map, and a behaviour change: the old path posed the urn and had no test for
   mask 2, so it never broke.
2. Placement 419, `06000072`: mode 0, mask 1, channel 21, removed after.
3. Placement 420, `06000073`: mode 0, mask 1, channel 72, removed after.

No script here has an event 3. Checked headlessly: 3000 frames idle and with channels 21 and 72 preset
give movement traces byte-identical to the build from before the generic path (log wording only); `06`,
`08` and `12` re-run idle are identical. The urn was probed with a temporary hook (since removed): while
posed it has two active script colliders, and a forced shot at frame 400 started `0600007a` and swapped
in the nine pieces. Read, not run: bullet traces test moving meshes and carry the collider handle into
`ImpactEvent::placement` (`projectiles.cpp`), which is what the shot test matches. A real bullet was not
fired at it.

Played by the user on 2026-12-05: the urn breaks when shot.

### Eighth map: `07000006`

Four script players, all now on the generic path:

1. Placement 807 (`Object_Radio`, at 32.4, 41.3, -24.6), `06000055` then `06000056`: modes 8 and 1, mask 2
   (bullet hit), removed after. `06000055` (1999 frames, one stream, the radio itself) loops from load
   (state 6). A bullet on the radio stops it and plays `06000056` (240 frames) once, then the player is
   removed. First shot trigger with a second script, and a behaviour change: the old path never played
   either script.
2. Placement 808, `06000066`: mode 0, mask 1, channel 52, removed after.
3. Placement 809 (`Script-IceTrigger`), `06000a28`: mode 64, mask 1, channel 40, removed after.
4. Placement 810, `06000071`: mode 0, mask 1, channel 131, removed after.

The radio needed one addition to the shot test. `SP_Hit` (0x1dc470) walks the collision list of each
object in the current script's streams. The loop's only stream names the placed radio model, for which
the port makes no script collider (`SpObjects` keeps the placed solid), so the shot test in
`update_script_models` now also counts a bullet whose `ImpactEvent::placement` is a placement of a model
that a stream of the current script names.

No script here has an event 3. Checked headlessly: 3000 frames idle and with channels 52, 40 and 131
preset give movement traces byte-identical to the build from before the generic path; the logs differ
in wording and in the new `06000055` at load. `07`, `11` and `1b` re-run idle are identical. With a
temporary hook (since removed) a forced shot at frame 400 stopped the loop, played `06000056` and left
state 5; the radio stream resolves to the anchor's own placed model, which has collision. A real bullet
was not fired at it.

Played by the user on 2026-12-05: the radio is on the desk and shooting it works.

### Ninth map: `07000011` (played and confirmed 2026-12-05)

Two script players, both now on the generic path. This is the first map where an event 3 fires.

1. Placement 263 (`SCRIPTPLAYER_COMP_QWORM2A`, on the "Computer to hack" at -19.3, 48.1, 29.5),
   `060008c0` (120 frames, hold at frame 0 of stream 1): mode 8, mask 1, channel 56, not removed. Loaded
   and looping from load (state 6), it stops on its hold at frame 0. Channel 56, the Q-Worm
   computer's output, releases it; while the channel stays on every update unpauses it, so it loops
   through the hold on each lap. The old path showed nothing before channel 56, then played the
   script once and ignored the hold.
2. Placement 313, `0600098a` (110 frames): mode 0, mask 1, channel 124, not removed. The fall scene of
   this map; it sets channel 98 at frame 103.

`finish_checkpoint_scene` now leaves a generic looping player alone: the two stairwell checkpoints list
`060008c0` as a scene to finish, and running a loop to its end and handing it over as a first play would
have sent the player to state 3, whose trigger turns channel 56 off. The checkpoints preset channel 56,
so the loop runs by itself. Not run: the checkpoints need the app.

Checked headlessly: 3000 frames idle and with channel 56 preset give movement traces byte-identical to
the build from before the generic path; with channel 124 preset the mission fails at frame 103 (the
channel-98 change). With a temporary hook (since removed): idle, the script sits at frame 0, paused, in
state 6 for the whole run; with channel 56 preset it runs from the second update and wraps every 120
frames. `06` and `0d` re-run idle are identical.

Seen in the same comparison, not from this work: `07000013` idle gives the same movement trace but
different NPC sight and firing frames than the baseline. That map is not on the generic path. The
likely source, read from the diff and not tested, is another session's uncommitted change to the
NoOpponent state in `sp_states_combat.cpp`. The user played that part of `07000013` on 2026-12-05 and the
NPCs engaged as expected.

### Tenth map: `0700000d` (played and confirmed 2026-12-05)

Three script players, all now on the generic path:

1. Placement 115 (`ScriptPlayer_ShippingCrane`), `060009ef` (3000 frames, nine streams, hold at frame 0
   of stream 3): mode 8, mask 1, channel 43, not removed. The same shape as the Q-Worm screen on
   `07000011`: loaded from the start and held at frame 0, so the crane and its load stand posed;
   channel 43 lets it run, and it loops while the channel stays on. The old path placed nothing
   until channel 43, then played the script once and ignored the hold.
2. Placement 377, `0600068f`: mode 1, mask 0, removed after. The opening scene.
3. Placement 492 (`ScriptPlayer_CraneRotate`), `06000a08`: mode 64, mask 1, channel 10, removed after.

Checked headlessly: 3000 frames idle and with channels 43 and 10 preset give movement traces
byte-identical to the build from before the generic path. The logs differ in wording and in the new
`060009ef` at load. Two extra NPC sound lines with channel 10 preset are also there with
`NF_SP_GENERIC=none`, so they come from the other sessions' uncommitted NPC changes. The crane's hold was
not probed separately; it runs the code probed on `07000011`.

### Eleventh map: `07000013` (played and confirmed 2026-12-05)

Two script players, both now on the generic path:

1. Placement 65, `060006d7` (350 frames, no holds): mode 1, mask 0, removed after. The opening scene.
2. Placement 161, `06000959` (25 frames, object `02000a2c`, holds at frames 0 and 16 of stream 1):
   mode 64, mask 4 (Action), channel 35, removed after. Posed and held at frame 0. The first Action
   clears the hold, starts the play and turns channel 35 on; the script runs to frame 16 and holds
   again. A second Action lets it run to its end (event 12 at frame 22 leaves the object where it
   stands), and the player is removed. The old path (`preload` + `latch_on_action`) set channel 35
   on Action and played straight through with both holds ignored, so one press did everything.
   Channel 35 comes on with the first press on both paths.

Checked headlessly: 3000 frames idle give the same movement trace and the same log with the generic
path on and off. With a temporary hook (since removed) pressing Action at updates 300 and 600: state 1,
frame 0, paused until the first press; then state 2 with channel 35 on, running to frame 16 and
pausing there; the second press runs it out. Not checked: the Action press through the real input path
on this map (the picker is the code used for the dragon on `07000003`), and where the object stands.

Read while here, for the switch-owned maps: `SP_Activate` (0x1dc338) first looks at the object the
player was created for (+0). Class 54 gets `GT_Activate` and then the normal Action; class 57 gets a
facing test and `Switch_Activate`, and the player's own Action bit is not set. Placed players are
assumed to have no such object. [INFERENCE: the caller that passes it was not read.]

### Twelfth map: `0700004a` (played and confirmed 2026-12-05)

Four script players, all now on the generic path:

1. Placement 42, `06000571` (5040 frames, hold at frame 1611 of stream 4): mode 1, mask 1, channel 34,
   removed after. The lift. It plays from the start. At frame 1610 its own event 13 turns channel 64 on
   and at 1611 it holds. With mask 1, `SP_Update` state 2 clears the hold whenever channel 34 is on.
2. Placement 289, `060006cf` (575 frames): mode 0, mask 1, channel 64, removed after. The scene where
   the charge is planted. Its last event turns channel 34 on, which is what releases the lift.
3. Placement 273, `060006cf` on channel 131, and placement 276, `060006d3` on channel 132: mode 0,
   mask 1, removed after.

Behaviour change: the lift starts moving again when the planting scene ends, with the charge still
armed. The old path kept the lift at its hold until the charge was disarmed
(`shaft_lift && !shaft_charge_disarmed_`, now skipped on the generic path). The charge code
(`update_shaft_charge`) is the port's own and stays; on the generic path the charge rides the deck from
the moment it appears instead of only after it is disarmed. [INFERENCE: how the original puts the charge
on the deck was not read. A satchel is a timed bullet (30 s for weapon 64) and a stuck one follows the
object it is stuck to, `docs/spec-weapons.md`.]

Checked headlessly, 5000 updates idle against the build from before the generic path: movement trace
identical up to update 2186, where channel 34 comes on. From there the lift moves, the shaft's later
channels (24, 63, 25, 69, 26, 62) fire as it passes, and the charge goes off 1800 frames later at the
lift's new height with "Mission Fail". On the old build the lift waits and none of those channels fire.
With a temporary hook (since removed): the lift script is at frame 1611, paused, from its hold until
channel 34. Not checked: disarming the charge while the lift moves (needs the laser in play), and
channels 131 and 132.

### Thirteenth map: `07000012` (played and confirmed 2026-12-05)

Four script players, all now on the generic path:

1. Placement 660, `06000530` (520 frames, 39 streams, holds at frames 1, 74, 99 and 134 of stream 8):
   mode 64, mask 2 (shot), damage threshold 120, removed after. Posed at frame 0. The first bullet on
   any of its objects starts it and it stops at frame 1. From there each 120 points of bullet damage
   landed while it is held lets it run to the next hold, and after the fourth it runs to its end, where
   event 13 turns channel 60 on. Damage that lands while it is moving is not kept. The old path posed it
   and had no way to start it (it never read shots), so the scene never played.
2. Placement 662, `060005bb` (25 frames, no holds): mode 64, mask 4 (Action), removed after.
3. Placement 765, `06000958` (120 frames, hold at frame 1): mode 8, mask 1, channel 52. The shape of the
   Q-Worm screen on `07000011`: loaded at the start and held, runs and loops while channel 52 is on.
4. Placement 767, `0600098a`: mode 0, mask 1, channel 124. The fall scene.

Checked headlessly: 3000 updates idle and with channels 52 and 124 preset give the same movement trace
with the generic path on and off. With a temporary hook (since removed) that sets the shot bit at
update 300 and adds 40 damage every 30 updates: holds at 1, 74, 99 and 134 in turn, channel 60 on at
update 1135. While posed the script has three solids and names twenty placed models, so bullets can
reach it. Not checked: real bullets on it in play, and how many shots a stage takes with each weapon.

### `0700000c` and `07000015` (played and confirmed 2026-12-05)

`0700000c` has two players, both mode 8 with mask 0 and no channel (`06000762`, and `0600090c` at scale
30): they loop from the start on both paths. `07000015` has no script players. Both give the same
movement trace and log with the generic path on and off over 3000 updates.

### Switches: ported behind the per-map switch

`Switch_Create` (0x1adcc0), `Switch_Update` (0x1adea8) and `Switch_Activate` (0x1b02a8), as read:

- Params: 0 channel, 1 script, 2 auto-reset delay in updates, 3 initial state, 4 one-shot, 5 disable
  channel. The channel starts at the initial state.
- The switch makes its own script player through `SP_Create` (0x1dc7e0): script = param 1, both modes
  8, mask 4, not removed, and the switch as the player's linked object (+0). So the script loops and
  stops at each hold; `0600006f` has one at frame 0 (off) and one at frame 6 (on).
- With initial state 1, creation clears the first hold and runs `SP_Update` until `SP_GetState`
  (0x1dc900: 2 in states 3 and 5, else 1 while not held, 0 while held) is 0 again, so the switch starts
  posed on.
- `Switch_Update`: nothing once a one-shot has moved. When the channel differs from the switch's own
  state, the state flips and `SP_UnPause` lets the script run to its next hold. With a delay, a channel
  away from its initial state counts updates and after `delay` flips the channel back.
- `Switch_Activate`: refused for a spent one-shot, for the player on channel 97, when the channel and
  the switch's state disagree, when the disable channel is on, and while the script is not held.
  Otherwise it flips the channel.
- `SP_Activate` on a player whose linked object is a switch (class 57) does a facing test and calls
  `Switch_Activate`; the player's own Action bit is never set. Class 54 (gun turret) gets `GT_Activate`
  first and then the normal Action.

In the port, on maps with the generic path: `SpObjects::update_switch`, the extra tests at the top of
`use_switch`, and a `switch_owned` script player per switch. Not ported: the facing test (the port
still picks a switch by distance), the time stamp written when a channel goes off, and param 6. The
per-map branches inside `use_switch` (laser tests, Kiko) still run after the new tests.
[INFERENCE: the original deletes a switch whose player could not be made; the port keeps one without
a script as a plain channel toggle.]

Switch params on the remaining maps (delay is 0 and the initial state is off on all of them):
`07000016` one switch on channel 144, not one-shot, disabled by 141. `0700000a` eight one-shot
switches on channel 97 (the player cannot use those) and one on 59, not one-shot, disabled by 60.
`0700000b` one one-shot on channel 9. `07000009` eleven one-shots on channels 124 and 125 and one on
55, not one-shot.

### Fourteenth map: `07000014` (played 2026-12-05; switches confirmed)

Two wall switches and fifteen script players, all now on the generic path:

1. Switches at placements 279 (channel 222) and 306 (channel 79), script `0600006f`: both one-shot.
   Action turns the channel on and the lever runs from frame 0 to its hold at frame 6 and stays
   there. A second Action does nothing. The old path flipped the channel on every press, so these
   could be turned off again, and played the lever script once straight through.
2. Nine hatch boxes, `06000a3b` (63 frames, no holds): mode 64, mask 4 (Action), removed after. The
   Action box and the drop through the floor at placement 266 are the port's own code and still read
   `started` and `staged`, which the generic path also sets.
3. `06000833` (channel 126), `0600062f` (channel 8), `06000848` (channel 9): mode 0, mask 1, removed
   after. Still played in world space (`script_origin`).
4. Three `06000708` (channels 133, 84, 84): mode 64, mask 1, removed after.

Checked headlessly: 2500 updates idle and with channels 222, 79, 126, 8, 9, 84 and 133 preset give the
same movement trace with the generic path on and off. With a temporary hook (since removed) using the
switch at placement 279: the first use turns channel 222 on and the script runs to frame 6 and holds;
a use five updates later, while it moves, is refused; a use 300 updates later is refused (one-shot).
Not checked: the hatch boxes and the drop at placement 266 in play, and the three scenes to their end.

### Fifteenth map: `07000016` (played and confirmed 2026-12-05)

One switch and fifteen script players, all now on the generic path:

1. Placement 347, `060009e9` (555 frames, holds at frames 0 and 548 of stream 7): mode 1, mask 1,
   channel 80, removed after. The shuttle bay lift. It loads at the start and holds at frame 0 until
   channel 80 comes on. At frame 180 the script itself turns channel 80 off, so it holds again at 548.
   The next time channel 80 comes on (the launch scene does it at its frame 2240) it runs out: event 12
   at 552 leaves the replacement car in the world, and the player is removed. The old path took
   `auto_play` off, staged it, and stopped it at its hold with `pause()` in the tick loop; that branch
   is skipped on the generic path.
2. Placement 272, `0600090a` (7810 frames, hold at frame 6): mode 1, mask 1, channel 185, removed after.
   The launch scene. It plays from the start and holds at frame 6 until channel 185. The old path
   staged it at frame 0, so on the generic path everything in it happens six frames earlier.
3. Placements 273 to 278, `0600090c` then `060008bc`: modes 8 and 1, mask 1, channels 187 (three) and
   189 (three), removed after. `0600090c` (380 frames) loops from the start. On the channel the player
   swaps to `060008bc`, which holds at frame 1 for a timed wait of 120; with mask 1 and the channel on,
   state 2 clears that wait on the next update. The old path never played `0600090c` and started
   `060008bc` on the channel.
4. Switch at placement 346 (channel 144, script `060008ba` with holds at 2 and 29, disabled by channel
   141, not one-shot). The Kiko branch in `use_switch` still decides what the press does.
5. Four `06000999` (channels 39 and 40): mode 64, mask 1. `06000631` (129) and `06000632` (130): mode 0,
   mask 1. `060009f6` (142): mode 64, mask 1. All removed after.

Checked headlessly: 2500 updates idle and with channels 39, 40, 130, 144, 80 and 187 preset give the
same movement trace with the generic path on and off. With channel 129 preset the trace is the same
until update 2353 and the launch scene's channels come six updates earlier (the hold at frame 6
against the old staging at frame 0). With channel 185 preset, 8600 updates give the same movement
trace and the same channel events. With a temporary hook (since removed): the lift waits at frame 0,
runs on channel 80, turns it off at 180 and holds at 548; the six exhaust players loop `0600090c` and
swap to `060008bc` at updates 1512 (channel 187) and 6710 (channel 189). Not checked: what first
turns channel 80 on in play, the lift's second release in play, the rider on the lift, and the switch
with Kiko.

### Sixteenth map: `0700000a` (played and confirmed 2026-12-05)

Nine switches and five script players, all now on the generic path:

1. Switch at placement 643 (channel 59, script `06000664`, 985 frames with holds at 2 and 497, disabled
   by channel 60, not one-shot). The executive laser console. Off is the hold at frame 2. When channel
   59 comes on the script runs to 497 and holds; when it goes off it runs on to 985, wraps and holds
   at 2 again. The switch refuses Action while the script moves, so for about eight seconds after a
   start the test cannot be cancelled, and for about eight seconds after a stop it cannot be started.
   The old path staged the script, resumed it on the channel, stopped it at frame 31, and put it back
   to frame 0 when the channel went off; a press always went through. The laser test timers in
   `use_switch` and `tick_laser_tests` are the port's own and still run.
2. Eight switches on channel 97, script `0600006f`, one-shot. The player cannot use these
   (`Switch_Activate` refuses the player on channel 97); when the channel comes on, every lever runs to
   its on pose. On the old path the player could flip channel 97 with Action.
3. Placement 60, `06000597` (25 frames): mode 64, mask 4 (Action), channel 58, not removed. Action plays
   it and turns channel 58 on; once it has finished, Action plays it again and turns channel 58 off.
   The old path also started it when channel 58 came on by itself, and allowed one play only.
4. Placement 681, `06000708` (channel 58): mode 64, mask 1, removed after. Placement 685, `06000744`:
   mode 64, mask 4, removed after.
5. Placement 779, `060009f0` (256 frames, hold at frame 0): mode 1, mask 1, channel 72, removed after.
   Loaded at the start and held until channel 72. Placement 780, `06000951` (120 frames, hold at
   frame 1): mode 8, mask 1, channel 72; held, then loops while the channel is on. The old path kept
   both back with the "Q-Worm" rule (`auto_play` off for players on a Q-Worm install channel).

Checked headlessly: 2500 updates idle and with channels 58, 72, 97 and 59 preset give the same
movement trace with the generic path on and off. With a temporary hook (since removed) turning
channel 59 on at update 300 and off at 1000: the console script holds at frame 2, runs from 301 to its
hold at 497 (update 795), then from 1001 round to frame 2 (update 1490). Not checked: Action on the
console in play (the placement's transform is at the origin, so the hook could not press it), the
laser test timers against the new refusals, `06000597` played twice, and guards raising the alarm.

### Seventeenth map: `0700000b` (played and confirmed 2026-12-05)

One switch and ten script players, all now on the generic path:

1. Placement 232, `06000048` (1239 frames, timed waits of 500 at frames 0 and 630) then `06000a09`
   (10 frames): modes 8 and 1, mask 1, channel 117, removed after. `06000048` loops from the start:
   it waits 500 frames, runs to frame 630, waits 500 again and runs round. When channel 117 comes on
   the player swaps to `06000a09`, whose event 12 at frame 5 leaves its objects in the world, and is
   removed. The old path showed nothing until channel 117 and then played `06000048` once with the
   waits ignored; it never played `06000a09`. What the objects are was not looked at. (The escape
   copter is a separate object, class 0x2f, with its own code.)
2. Switch at placement 249 (channel 9, script `0600066d`, 60 frames with holds at 0 and 59, one-shot).
   The script also turns channel 9 on itself at frame 58. The port's branch in `use_switch` that only
   ever sets this channel still runs.
3. Placement 326, `060009f9` (50 frames, hold at frame 23): mode 64, mask 1, channel 119, removed
   after. Channel 119 starts it; at frame 10 the script turns channel 119 off, so it stops at 23 and
   waits for channel 119 to come on a second time, then runs out (event 12 at 49). The old path played
   it straight through.
4. Placement 355, `060009fb` (390 frames, hold at frame 1): mode 1, mask 1, channel 78, removed after.
   Kiko's warning: loaded at the start, held at frame 1 until channel 78. Placement 347, `060009ee`
   (256 frames, hold at frame 0): mode 1, mask 1, channel 76, the same shape. The old path's "mode 1
   waits for its channel" rule for this map stood in for these two holds.
5. Placement 298, `060008bd` (120 frames, hold at frame 1): mode 8, mask 1, channel 76. Held, then
   loops while the channel is on.
6. `06000037` (channel 9) and `06000035` (channel 10): mode 64, mask 1. `060004fa` (45), `060004f9`
   (51) and the fall scene `0600098a` (123): mode 0, mask 1. All removed after.

Checked headlessly: 2500 updates idle and with channels 9, 10, 45, 51, 117, 76, 78, 119 and 123
preset give the same movement trace and the same channel, text and music lines with the generic path
on and off. With a temporary hook (since removed): idle, `06000048` leaves its first wait at update
499, holds at 630 from 1129 to 1628 and is back at 0 at 2237; `060009fb` sits at frame 1 and
`060009ee` at frame 0. With the channels preset: `06000048` swaps to `06000a09` at once, the switch
script runs to 59, and `060009f9` stops at 23 after turning channel 119 off at update 10. Not
checked: any of it in play, and the second release of `060009f9`.

### Script objects and the key track's opacity

Found on `0700000a` after it was confirmed: the Q symbol (`02000a22`, script `06000951`) showed on the
computer screen before the Q-Worm was installed. The generic path loads that looping script at the
start and holds it at frame 1, as the original does, and the port drew its object solid.

`Script_GetInterp` (0x1da158) returns two more values per key besides position and rotation: the
float at key +32, times the script's scale (+148), which `Script_Interp` (0x1d9a08) applies as a
uniform scale when it is not 1; and the float at key +36, which becomes a byte (`* 255 + 0.5`) stored
at obj+262. In `06000951` that value is 0 at frames 0 and 11, 1 at 60 and 0 at 120, so the symbol is
transparent while held and pulses once per loop while it runs. The same four keys are in `060008c0`
(`07000011`), `06000958` (`07000012`), `060008bd` (`0700000b`) and `060009e8` (`0700000d`); of 195
scripts in the mission bins, 34 have any key that is not 1.

The port now reads key +36 (`CutscenePlayer::key_alpha`, `EntityPose::alpha`) on every path and
leaves a script object out of the draw list while its byte is 0. Not done: a blended draw, so the
symbol appears at full strength as soon as the byte is above 0 and goes at 0 instead of fading; and
the scale from key +32, which the port uses only as a camera's field of view. Checked with a
temporary hook (since removed): the byte is 0 while `06000951` is held and runs 0, 16, 94, 172, 250,
196, 132, 68, 4 over one loop. All 20 mission maps give the same movement trace as before the change.
Not looked at in play.

### Eighteenth map: `07000009` (played 2026-12-05; lifts, switches and console reported working)

Twelve switches and three script players, all now on the generic path. With this the three Night Shift
maps (`09`, `0a`, `0b`) are all on it.

1. Placements 21 and 22, `0600007e` and `0600007d` (1080 frames, 21 streams, holds at frames 1 and 531
   of stream 9): mode 8, mask 4 (Action), not removed. The two garage lifts. Each loads at the start,
   loops, and stops at frame 1. Action lets it run to 531, where it stops again; Action there lets it
   run on to 1080, wrap, and stop at frame 1. The old path staged each lift, resumed it on Action,
   stopped it with `tick_to_hold` in the tick loop and staged it again at the end; that branch is
   skipped on the generic path. The Action picker still measures to the lift's two button objects
   (`020006b2`, `020006b3`), the port's own rule, and on the generic path takes Action only while the
   lift stands at a hold.
2. Placement 70, `0600059b` (25 frames, holds at 0 and 16): mode 64, mask 4, channel 57, removed after.
   The shape of `06000959` on `07000013`: first Action plays to frame 16 and turns channel 57 on, a
   second Action finishes it. The old path did all of it on one press.
3. Switch at placement 71 (channel 55, script `06000667`, 985 frames with holds at 2 and 497, not
   one-shot). The office laser console, the same shape as the executive one on `0700000a`.
4. Eleven switches on channels 124 and 125, script `0600006f`, one-shot. One press turns the channel
   on; every switch on that channel then moves to its on pose and is spent.

Checked headlessly: 2500 updates idle and with channels 57, 55, 124 and 125 preset give the same
movement trace with the generic path on and off. With a temporary hook (since removed) pressing
Action at one lift's buttons: the press at update 300 starts it (the buttons go from y -368.0 to
-375.7), a press at 400 while it moves is not taken, it stops at frame 531 at update 829, and a press
at 1200 runs it round to frame 1 by update 1749. Not checked: riding a lift in play, the second lift,
`0600059b`, the laser console and its timers, and the hand-over to `0700000a`.

### Night Shift playthrough, 2026-12-05: four reports

Outcome: after the fixes in this section and the three that follow it (start floor, momentary Touch
triggers, the roof door's Action), the user replayed Night Shift and reported all of it working,
2026-12-05. That covers `07000009`, `0700000a` and `0700000b` on the generic path, the lift doors,
the lower start and lift ride, the roof door and cutscene, and the checkpoints.

The user played `07000009`, `0700000a` and `0700000b` in order and reported four things.

1. **`0700000b` started on the upper floor.** The map has three start markers: class 45 at
   (9.9, 48.5, 21.5), class 36 `Player_1` at (28.9, 13.3, 28.7) and class 45 at (-0.4, 58.5, 27.1).
   `find_spawn_points` took the first in map order. It now puts class 36 markers ahead of class 45
   ones. Of the mission maps only `0700000b` changes its start. [INFERENCE: what class 45 is for was
   not read; `0700000a` and `07000016` also have one, placed after their class 36 marker.]
   The lower start is about 20 m from the outside lift, which stands at the bottom for its first 500
   frames. Not checked: walking onto it and riding it up.
   `Player_Start` (0x190fd0) confirms the choice: both classes call `Player_AddNewStartPos`
   (0x195c00), class 36 with flag 1 and class 45 with flag 0, and `Player_Start` only takes entries
   with flag 1 (the first whose param-0 channel is 0 or on, else the first).
   First try killed the player at once: the marker is at y 13.28 and the outside terrace it belongs
   to is at 13.98, so the floor probe (0.1 above the marker, 3 down) found nothing, Bond dropped
   onto the ground-level fall volume (channel 122, top at y 12.0) and the fall scene ran on update
   15. `Player::stand_at` now looks for a floor up to 1.5 above the marker when there is none
   below, and Bond starts on the terrace. [INFERENCE: how the original gets him onto that floor was
   not read.] Checked: 4000 updates idle with no channel 122 and no fail; no other mission map's
   start moves.
2. **A lift car hanging still while the lift ran.** `06000048` moves two placed models: `02000367`
   on stream 0 and `02000421` on stream 1, attached to stream 0 with keys of its own at zero. The
   poses handed to `SpObjects::update_script_entities` were each stream's own keys, so the attached
   part never left its placement. They are now composed with the parent's pose first, as
   `Script_Interp` does with the stream at +37. Checked: the movement traces of the other nineteen
   mission maps are unchanged. Not checked in play.
3. **The fall scene after the parachute jump.** On `0700000b` the mission completes through channel
   65 (the parachute pickup's channel 63, then the ring of volumes on channel 64 below the roof edge),
   and the fall scene `0600098a` starts on channel 123 = 121 or 122, where 121 = 87 and 120 (a ring at
   mid height) and 122 is a ring at ground level. `SP_Update` state 0 only loads a script while
   `Mission_Status` (0x1830d0) is 0 or 1; the port tested for failed and done but not for succeeded,
   so the scene could start during the four seconds after "Mission Complete". It now tests for
   succeeded too. That explains the falling animation followed by "Mission Complete". It does not
   explain the runs that ended in a death: there the fall scene must have started before channel 65
   came on, and why was not found.
4. **The lift doors at the `0700000a` start stay shut and can be walked through.** They are two
   class 226 objects (`room-m_LIFTDOOR2`, `room-M_LIFTDOOR1`, params 1 1 0 0 65535 0), not doors and
   not script players. Class 226 is the original's SIMPLESCRIPT (`SS_Create` 0x1a9c58, `SS_Update`
   0x1a9948, `SS_Operate` 0x1a9df8, `SS_Activate` 0x1a9ea8): an object with its own key path and a
   mode in param 0. The port handles only mode 0x40 (as a channel-driven door) and treats every
   other mode as a touch trigger that writes to the channel numbered by the mode. Mode 1 was not
   ported, so these never moved and had no solid. Fixed afterwards; see the class 226 section.

### Touch triggers are momentary in the original

Reported on `0700000b`: after the cutscene that sends Bond to the roof (`060004fa`, channel 45), the
fall scene played and killed him.

`Trigger_Calc` (0x1b1900) runs once an update: it clears the output channel of every trigger of type
2, then calls `Trigger_Update` (0x1b1a78) on each of them, which ORs the touch back in
(`channels[out] |= touched`). So a Touch trigger (`Trigger_Touch`, class 235) is on only while
something is inside it, and several on one channel OR together. TouchOnce (`Trigger_TouchOnce`,
class 234, type 1) is the one that latches. The port latched both, except for a hand-picked list on
`07000014`.

On `0700000b` the fall scene runs on channel 123 = 121 or 122, with 121 = 87 and 120. Channel 120 is
a ring of Touch volumes at mid height that the outside lift carries Bond through on the way up, and
channel 87 comes on at the end of the roof cutscene. With 120 latched from the ride, 121 came on the
moment 87 did.

First put behind a per-map switch, `SpObjects::touch_triggers_momentary`, on for `0700000b` only
(on every map since 2026-12-07, see "Touch triggers momentary on every map"): class 235 outputs are cleared before the
touches are sampled, and they and the AND/OR outputs fed by them are kept out of the drone-side
channel mirror so the clear holds. Checked headlessly with channel 120 preset and the cutscene run:
with the switch off, channel 121 comes on one update after 87, the fall scene starts and channel 98
follows; with it on, none of that happens. The idle run and channels 9, 76 and 78 give the same event
log either way, and the other 19 mission maps are untouched. Not checked in play. Every other map
still latches its Touch triggers.

Follow-up the same day: the roof door on `0700000b` (a class 235 trigger with mask 4, channel 53,
gated by 79) stopped answering Action. `Trigger_Activate` (0x1b2318) writes the channel directly and
the original's next `Trigger_Calc` pass clears it, so the objects updated in between see it once.
In the port the clear is the first thing in the update, so the press was gone before the sequence
on channel 52 (54 then 53) looked. An Action on a momentary trigger now counts as a touch for the
next update. Checked with a temporary hook (since removed) pressing at the door with its gate on:
without the carry-over channels 52 and 45 stay off; with it they come on and `060004fa` starts.

### Night Shift debug checkpoints

Added to the checkpoint menu (`kNightShiftCheckpoints` in `src/app/session_sp.cpp`, mission base
`07000009`): `night-office` (start of `0700000a`), `night-executive` (start of `0700000b`),
`night-roof-door` (by the roof door on `0700000b` with channels 75, 76, 77 and 6 set, so the door is
armed) and `night-roof` (the same channels, `060004fa` finished, on the helipad). Each was launched
headlessly in the app with `--checkpoint`: the presets are applied and the player is placed, and a
captured frame shows the corridor for the door one and the helipad for the roof one. Not checked:
which way the player faces at the door, and pressing the door from the checkpoint in the app.

### Class 226, the original's SIMPLESCRIPT

Read: `SS_Create` (0x1a9c58), `SS_Update` (0x1a9948), `SS_Operate` (0x1a9df8), `SS_Activate`
(0x1a9ea8). An object with a key path of its own (it is not created without one).

- Params: 0 mode, 1 one play only, 2 operate mask, 3 value channel, 4 sound (0 = none), 5 stop time,
  6 spline, 7 unknown. The clock runs in key units, `(keys - 1) / frames` a frame, frames defaulting
  to 75.
- `SS_Operate`: operated when something in the mask touches it (2 bullet, 8 player, 16 drone), or
  when the value channel is on. Without mask bit 1, being operated turns the value channel on.
- Mode 8 loops the path. Mode 64 waits; operated, it plays its sound and goes to mode 1. Mode 1
  plays: past the last key the clock goes back to 0 and the mode becomes 0 (done) with param 1 set,
  else 64 again. A clock a hair past the stop time also goes back to mode 64.
- `SS_Activate` (Action, mask 4): mode 1, and the value channel on.

The port had mode 64 on a channel as a channel-driven door, and made every other one a touch
trigger writing to the channel numbered by its mode. On `0700000b` one of those, by the upper lift
landing, wrote to channel 64, which is the ring the parachute exit waits for after channel 63.
[INFERENCE: this is a likely cause of the deaths on the parachute jump; not reproduced.]

Now, on every map: mode 1 plays from the first update, mode 64 with mask 4 and no channel plays on
Action, and no object of the class writes to a channel named by its mode. Not ported: mode 8 (none
placed on the mission maps), operation by touch, replay (param 1 = 0) and the stop time. The objects
left still by that are the shot-operated ones (mask 2): 16 on `07000001`, 11 on `07000002`, 7 on
`07000003`, 22 on `07000006`, 3 on `0700000c`. They were still before as well.

The lift doors at the `0700000a` start (placements 524 and 525, mode 1, five keys, 75 frames) now
open from the first update and are solid until they do. Checked with a temporary hook (since
removed) and by all 20 mission maps giving the same idle movement trace as before. Not seen in play.

### Last map: `0700001b` (both rounds played and confirmed)

All 74 placed script players are on the generic path, the eight couplings included, and the missiles
follow the original's own routine. With this every mission map is on the generic path. Switched on
after the user described the old path's state on this map (missiles invisible until launch, objects
flying into the player) and said differences were acceptable.

Enable channels. This is the only map that uses param 9. `SP_Update` tests the enable channel (+50)
before anything else, `Script_Update` included, so a player whose channel is off is frozen. On the
generic path such a player's script does not tick. `SP_CreateScriptPlayer` loads every mode but 1
itself, before any channel test, and `SP_LoadScript` ends with one `Script_Update`, so such a player
stands at its first frame with its objects made; mode 1 loads from `SP_Update` (state 7), after the
test. The port first deferred both, which was wrong for modes 8 and 64. No other map has a player
with an enable channel and a mode other than 1.

Missiles. `SpaceMissile_Update` (0x1aa118), class 57 with params 0 deploy script, 1 launch script,
2 divert script, 3 delay in seconds, 4 bay number, 5 launch result channel, 6 disabled result
channel, 7 start channel:

- `Create_SpaceMissile` (0x1a9ef0) loads the deploy script, plays it and updates it once. The
  placement itself has no model: the bay, its hatch and the missile `020007e5` are objects of the
  deploy script, opaque from its first key, so this is what puts the missiles on their launchers
  from the start. (It also loads the scripts of params 8 to 11, updated in states 1 to 3; not ported.)
- State 0 waits for the start channel (19 = 193 and 194, a placed AND) and then for the delay, and
  does not update the deploy script.
- State 1 runs the deploy script until it holds. `0600092a` (3300 frames) turns channel 181 on at
  frame 10, which enables the bay's waiting-missile loop (`06000a2b`/`2c`/`2d`); channel 31 at frame
  359, which enables the bay's coupling and its exposure loop (`0600090x`); channel 171 at 3240; and
  holds at 3299.
- State 2 reads the channel numbered by the bay (1 to 8). On: the divert script. Off: the launch
  script.
- State 3 runs that script out and writes the result channel.

A coupling (`060007e2` to `060007ea`, mode 1, damage 20, enable 31 to 38) plays to frame 650 and
holds; 20 points of bullet damage on its objects release each of its holds at 650, 665 and 680; at
682 it turns the bay's channel on. So the port's own hit counting, the weapon test (50 or 51 only)
and `tick_to_hold` are not used on this path; `MissionSystem::update_space_missile` is the new
routine. Kept from the old path: `fail_mission` on a launch, and not drawing the coupling's hit mesh
`02000a41`.

Timing against the old path: the opening scene `0600085c` turns channel 190 on at frame 790 and 191
at 1999, and `060009a4` and `06000928` wait for 191. The old path started `060009a4` at once, so
channels 24, 28 and 115 came on at update 1200, during the opening; now they come on at 3199. The
sixteen `06000832` (mode 1, damage 20, hold at 0) now wait to be shot instead of all playing at the
start.

Checked headlessly with channels 193 and 194 preset, 5200 updates. Left alone, bay five (delay 0)
deploys at update 1, turns 185 on at 10 and 35 on at 359, its coupling runs to 650 and holds, the
deploy script holds at 1800, the launch script plays and channel 199 and "Mission Fail" follow at
3000. With a temporary hook (since removed) feeding the held coupling 20 damage every 20 updates, it
steps through 650, 665 and 680, turns channel 5 on at update 1061, and the missile takes the divert
script and turns channel 25 on at 3510. 9000 updates idle run without a crash or a fail. The other 19
mission maps give unchanged movement traces.

After the user's first replay (missiles still appeared only at launch, objects still hit Bond; the
three-stage couplings worked), two causes were found and fixed:

- The deploy scripts were only loaded when a bay started (see `Create_SpaceMissile` above).
  `update_space_missile` now loads each at the first update and `tick()` leaves an idle bay's script
  out.
- `SpObjects::update_script_entities` is the old box layer: for every script object whose model is
  also a map placement it poses that placement at placement transform x key pose, draws it there and
  adds bounding boxes of its collision leaves as movers. On this map those placements are templates
  parked at the origin (and at -0.4, -26.3, 0), while the key poses are relative to each script
  player, so the layer drew a second copy of every scripted object in the middle of the rig and put
  its boxes there, the passing shuttle's thirty included. That is what knocked Bond about, and it
  also caused the 3.3 drop at update 1999 noted before. On this map's generic path the call is now
  `hide_only`: the templates are hidden and nothing is posed; each script object is already drawn and
  collided with its real mesh by `update_script_models`. The other maps still use the layer.
  `Script_CreateEntity` (0x1d8968) confirms the rule: it makes a new object
  (`control_create_object`), gives it the model by hash (`hashtable_set_object_to_entity_gfx`, which
  only calls `Control_SetGList`) and never reads the template's position; `Script_Interp` poses it
  from the script. So the layer is wrong wherever a template is parked away from the origin. The
  switch is `hide_templates` and applies to placements flagged 0x2000 without 0x8000.
- Same fix on `0700000b` (user's question about the extra lift and vent grates). The layer drew the
  outside lift (`02000367` and its attached `02000421`, template at 14.4, 0, 15.3; the mesh itself
  sits at local z 23 to 27) about 20 from the real car, a second vent grate `020006d9` 0.6 from the
  real one (template 250) and one at the map origin (template 248), and `02000a8b` 10 below its
  script copy. With the layer off for templates a player put on the car top by a temporary hook
  (removed) is carried from y 16 to 53. Not seen in a picture.
- Then also on `0700000a` (`020005e1`/`e0`, the start lift's doors, layer copy 1.2 away; `02000750`,
  layer copy about 4 away) and `07000009` (`020005ea`/`ed`, layer copy 2.5 away). Idle traces and
  logs over 3000 updates are identical before and after on both; nothing else was checked there. The
  maps outside Night Shift and the space station still use the layer for templates.

What the "debris" was on the old path: the sixteen `06000832` objects are the solar panels under the
start point (6.4 by 7, drifting 45 away along their normal over 595 frames); the old path played all
sixteen at the start. `060007fc` flies the shuttle `02000823` (41 by 23 by 59) in a straight line
over the rig, its mesh no lower than y 29 above the start point at update 2160 and y 4 at 2400 near
x 52 to 99, z -75 to -22. That pass is in the data and is left as it is.

Checked headlessly after these: all eight deploy scripts load at the first update; 9000 updates idle
with channels 193 and 194 preset give no position jump at all (the old path moved the idle player
15 along z from update 2155; the first generic version dropped him 3.3 at 2000); bay five still
launches (channel 199 and "Mission Fail" at 3000) and, with the temporary coupling hook (removed),
still diverts (channel 5 at 1041, 25 at 3510). Smoke test passes. Not seen: the missiles on their
launchers in a picture (the two frames taken from the app show the start view, which has no bay in
it).

Not looked at: the guards that do not leave their rooms and the doors that vanish when shut, which
the user also reported on this map; neither is a script player. The box layer's draw override could
be related to the doors and was not checked.

### `0700001b`: the guards and their doors (played and confirmed 2026-12-07)

The user's two remaining reports on this map, after the script work was confirmed by replay.

Doors vanishing when shut: not reproduced any more. The two door sets are `06000818` (mode 8, hold at
frame 0, channels 28 and 24). On the generic path with the template layer off they open at update
3199, close by 3800 and stay drawn at frame 0 with all eight objects opaque. The old path staged
them by hand and the layer posed their templates; one of those was the cause. Checked by probe, not
in a picture.

Guards never leaving their rooms: the astronauts (drone type 29) had no flight in the port. Only
Drake had hand-written states; the others hovered, then tried to walk a ground route, which fails
here. Ported from the original:

- `NDrone2_DSTATE_AstronautLaunch` (0x16dd28): flight on, the mission path assigned and flown,
  then CombatMove; with no path CombatMove at once. The waypoints are flown at a steady 6.9 as was
  already done for Drake (inference: the port has no flying mission-route follower).
- `NDrone2_DSTATE_AstronautCombat` (0x174458) and `CombatMove` (0x174550) with
  `DroneMove_AstronautCombat` (0x154618) and `DroneMove_AstronautAnim` (0x155ea0): face the
  opponent, fire while he is seen; after a pause of 2 to 7 seconds pick a point 10 to 20 from him in
  a random direction, accept it only inside an AI box of kind 3, and thrust toward it at 2 for at
  most five seconds or until within 3.
- `NDrone2_Move` (0x14eff8) adds the unit direction to the destination times the thrust, not the
  raw offset. `Drone_CollisionHandler` (0x140968) damps the flight velocity by 0.98 an update while
  flag 0x40 is set; the port had 0.9, which capped a thrust of 2 at about 0.3 a second.
- Inferences, marked in the code: the hover and thruster poses count as weapon raised, and the
  ready-to-fire cone ignores height for them (the port turns an astronaut in yaw only). Without both
  they never fired.

Not ported: the three conditions under which the original leaves the facing alone, the hit and death
moves (a knock of 5 and clearing flag 0x40), and Drake, who keeps the port's own states.

Checked headlessly, idle player: the first two astronauts leave the hub at update 3199, fly their
path and then move around the player at about 1.5 a second, 10 to 20 away; the player goes from 100
to 54 health by update 6500. The missile test still launches and the smoke test passes.

### Old script-player path deleted (2026-12-07, not played since)

Every mission map was on the generic path and nothing else builds `SpObjects` (multiplayer uses
`ObjectWorld`; `07000024`, `07000025` and `07000046` have script players or switches but no mission
row). So the per-map switch `sp_generic_script_players`, its `NF_SP_GENERIC` override and everything
only reachable with it off are gone, about 320 lines net:

- the old loader for classes 41 and 217, with its per-level hash and auto-play edits for `0700001b`
  and Omega, and the Q-Worm auto-play exception;
- the old half of `start_ready_scripts` (garage lift, laser console, `0700001b` doors and attack
  wave, the executive-floor wait), which is now one call to `update_script_player` per player;
- the hand-run holds in `tick` for the garage lift, the shaft lift, the shuttle lift and the
  couplings;
- the old missile controller in `update_space_station` and its coupling hit counting;
- `CutscenePlayer::next_hold`, `first_hold` and `tick_to_hold`, which only those callers used.

Earlier sections that mention the switch or `NF_SP_GENERIC=none` describe the code as it was then.

Checked: 12000 idle updates on each of the 21 maps, plus `0700001b` with channel 31 on, give
byte-identical traces and logs before and after; the disc smoke test passes. Not checked: anything
in play. Left alone because it still runs on the generic path: every unguarded per-level branch
(shaft charge, shuttle lift rider, gondola, Countdown hatch, laser tests, `script_origin`), and
scripts started outside a script player, which still ignore event 3 (`generic_holds` off).

### Touch triggers momentary on every map (2026-12-07, played and confirmed)

`Trigger_Calc` is not per level, so the per-map switch is gone: every class 235 trigger with an
output channel is cleared each update and is on only while touched. The `NF_TOUCH_MOMENTARY` override was deleted after the user's replay. Countdown's
hand-picked list of return plates (12, 15, 17, 18, 33, 42) is covered by the rule and removed.

One real fault found on the way: the port ran all triggers in one loop in placement order, so a
trigger placed before the Touch volume that feeds it read the channel just after the clear and
never saw the touch. On `07000001` that is the exit to `07000002` (load point #18, touch volume
#180, channel 16): with momentary on it never fired. `Trigger_Calc` updates the type-2 triggers in a
pass of their own straight after the clear; the port now does the same.

Checked with a temporary hook (removed) that held each Touch channel on for updates 200 to 400, old
latching against momentary, on all 20 other maps (60 channels on 13 maps; `04`, `09`, `13`, `15`,
`16`, `1b`, `4a` have none that write a channel):

- `07000001` channel 16: the exit fires in both.
- 55 channels differ only by the channel going off again at update 400.
- `07000005` channel 114 (drone touch, mask 16): latched, channel 116 and sound 228 follow at
  update 5413; momentary, they do not, because no drone is in the volume by then.
- `07000007` 138, `0700000c` 36, `0700000d` 9: latched, music event 13 was sent every update for
  the rest of the run; momentary, only while touched.
- Idle runs without the hook: `07000005` channel 125 goes off at update 107 and `0700000d` channel 77
  goes off and on (2, 801, 4302) where both used to stay on. Nothing else in those logs changes, and
  the other 19 maps are byte-identical to before.

Also added from the same routine: on `07000005`, channel 164 (the alarm OR) sets channel 111 and it
stays set. No placed object reads 111 and what does was not found, so its effect is unknown; the
idle run is unchanged. (`0700000b`'s 52 sets 45 was already there.)

Not checked: anything in play, and whether any consumer still relied on the latch in a state the
idle player never reaches (gated triggers were only forced while their gate was open). Not changed:
the three class 220 triggers of type 2 on `0700000c`, which the original also clears.

### Class 226 operated by a shot (2026-12-08; lamps, scrolls and gong confirmed in play, barrel racks and pulleys not played)

59 of the 95 placed class 226 objects did nothing: every one with mask 2 (a bullet operates it).
They are the lamps, scrolls and pictures on `07000001` (16), `07000002` (10, plus the gong) and
`07000003` (7), the two barrel racks on `07000006` (22) and three pulleys on `0700000c`.

Read from `SS_Create` (0x1a9c58), `SS_Update` (0x1a9948) and the operate test at 0x1a9df8:

- Operated means a contact of a class in the mask this update (bullet 2, player 8, drone 16) or the
  value channel (p3) being on. An operated object whose mask lacks bit 1 turns its channel on.
- Mode 64 waits; once operated it starts sound p4 and goes to mode 1, which plays the track at
  (keys - 1) / duration per update (duration 75 when the path gives none).
- At the end the time goes back to 0 and the mode to 0 if p1 is set (finished for good) or to 64 if
  not (it can be operated again). Nothing is evaluated while waiting, so it rests on its last pose.
- p5 is a stop time in keys, rounded down to whole updates of travel: on reaching it the object
  waits in mode 64 and carries on from there when operated again. Every placed value (15 to 60) is
  far past its track's last key (1 to 8), so no placed object ever stops there.

Ported onto the existing motion objects (`DoorObject` with `signal_driven`): the bullet test, the
channel write, replay and the stop time. So a shot lamp swings and can be shot again, the gong
plays sound 584, and one shot barrel turns channel 14 or 43 on, which sets off the rest of its rack.

Inferences, marked in the code:

- The bullet is taken from the weapon system's impact on the object's moving collision mesh (all
  59 have one), not from the object's own contact list.
- Sixteen barrel supports on `07000006` and one already-ported object on `0700000d` (#112) are
  placed leaning one way while their first key, read as door tracks are, leans the other (x and z
  of the rotation negated). A track whose first key only matches the placement that way is now read
  that way throughout. Which reading the original's evaluator uses was not read. One lock bolt on
  `0700000c` (#182) and one object on `07000011` (#312) match only the plain reading; every other
  tracked object matches both.

Checked with a temporary hook (removed) that operated one object as a bullet would: lamp #29 on
`07000001` plays for 75 updates and plays again 2000 updates later; the gong #293 on `07000002`
plays with its sound; barrel #354 on `07000006` turns channel 14 on and all 13 objects of that rack
play; pulley #351 on `0700000c` plays. All 59 rest exactly on their placed pose. Idle traces on all
21 maps are unchanged and the smoke test passes.

Not checked: a real bullet reaching any of them, how any of it looks, and the barrels' collision as
they roll. Not ported: mode 8 and operation by a player or drone touch (nothing placed uses either),
p7, and the end test's extra key of travel (`keys - 1 < int(time)`), which delays a replay slightly.

### Proposed order for the rest

Nothing left on this list.

## Older bug list (`bug-track.md`), from 2026-12-08

### Ronin turrets on `07000012` (played and confirmed 2026-12-08: aim, walls, shooting one dead)

Reported: the turrets aim perfectly at Bond even behind a wall and fire the moment he is exposed; the
real game has a spin-up.

Read: `GT_Update` (0x180498), `GT_Track` (0x17f9c8), `GT_Create` (0x17ffa0) and the small routines
after 0x181408, decoded by a subagent and spot-checked at 0x1809dc to 0x180bb0. One object class
(39, GUNTURRET) is both the Ronin case (p0 = 0; three placed on `07000012`) and the ceiling guns on
`0700000a/0b` (p0 = 1). The port has two separate hand-written versions, `mission_ronin.cpp` and
`update_ceiling_guns` in `mission_security.cpp`.

What the original does while active (state 4):

- Target: the nearest candidate within 50 (squared 2500) that is in the front half-space of the
  case's deploy direction and has a clear line from the muzzle. A gun keeps its current target if it
  is still first or second on the list.
- Aim: each update the orientation slerps towards the target by 4 x the frame time. There is no
  rate cap and no test that the gun is lined up.
- Fire: a timer runs only while there is a target; past 0.1 s it fires one round along the barrel as
  it points at that moment, sound 266. There is no spin-up, warm-up or second sight test. The timer is
  not cleared when the target is lost.
- With no target the gun stays as it points.
- 200 rounds and 100 health. Out of either, it goes to state 6 for good: smoke for ten seconds, and
  in single player the wreck stays.
- Action on an active Ronin folds it (states 2 and 3) and it becomes a pickup of weapon 82.

So there is no spin-up as such. What the report describes is most likely the lag: the original starts
firing at once but the first rounds go where the barrel still points.

The port differed: it turned at a fixed 0.064 rad per update, held fire until within 0.08 rad, then
fired exactly at the target; after 200 rounds it folded itself up into a pickup; it could not be
damaged. Changed to the original's: eased aim (yaw and pitch separately, the port's own
simplification of the slerp), fire along the barrel every 0.1 s while a target exists, state 6 on
empty or on 100 damage to its case, alert music every update with a target.

Checked with a temporary hook (removed) that stood Bond 6 in front and 2 to the side of gun #654: the
aim closes on 0.32 rad over about a second, a round goes every 7 updates, the first two miss and
Bond's health then falls about 2.5 a round. Idle traces on all 21 maps unchanged; smoke test passes.

Not checked: anything in play; a wall between Bond and a gun; shooting a gun to death.
Not ported: a placed gun also considers NPCs and helicopters as targets (the flags that filter them
were not identified); the smoke and the death emitter; the scramble by weapons 74 and 76 (state 5);
manning the gun (state 7).

### Fire mode switch: animation, silenced sound, guard hearing (confirmed in play 2026-12-08)

Reported: the PP7's silencer does not screw on, and the silenced mode sounds the same.

- Animation: `Player_WeaponSelect` (0x1a2cc0), for a new mode on the same gun model, plays the
  script at weapon def +200 with `AnimScriptAddSpeed` at 1.3 and sets anim state 8. The port had
  that field as `unk200` and played the draw script instead. It is now `anim_mode_switch`. For the
  PP7 it is `06000828` going to silenced (five sounds 248, silencer on) and `06000829` coming back
  (five sounds 249).
- Sound: both modes share one fire script, whose sound command names `SFX_WEAPON_PP7_SHOT_01`
  (1027). `AnimProcessScriptCmds` (0x1c1ff8) swaps a script's sound by the weapon in the owner's
  hands: 1 to 2 for weapons 7 and 9, 1027 to 2 for 3 and 5, 250 to 507 for 20, 262 to 644 for 30
  to 35, 481 to 1538 for 16, 4 to 1540 for 22 and 23. Ported as `anim_sound_for_weapon`.
- What the guards hear was already different: the positional shot is the def's own `fire_sound`,
  1068 for the PP7 and 1067 (`..._SILENCED_SHOT`, range 30 instead of 50) silenced.

Checked headless on `07000005` with a scripted PP7: unsilenced shot 1068 + 1027; mode switch plays
five 248s over about two seconds; silenced shot 1067 + 2; switching back plays five 249s; then 1068
+ 1027 again. Idle traces on all 21 maps unchanged; smoke test passes.

First replay (2026-12-08): the animation and the silenced sound are right, but the silencer was
invisible while the hand screwed it on, and the silenced shot alerted every guard. Two more fixes:

- Silencer during the switch: `Player_WeaponFiring` (0x1a5534) clears datum 0 in anim state 8, and
  the port also hid the skin's own copy of the part, so nothing was drawn. The skin's copy is now
  left showing while the switch script plays ([INFERENCE]: where the original hides that copy the
  rest of the time was not found). Seen in a headless capture at update 415: the silencer is in
  the hand at the muzzle.
- What guards hear: `Sound_Alertness` (0x1ddc48) gives each playing sound its alertness inside its
  inner radius, falling in a straight line to zero at its outer radius, and nothing beyond; looping
  sounds do not count. The port used a fixed 50 for every sound and only counted positional sounds.
  So a bullet impact (effect 295: alertness 20, radii 2 to 15) was heard 50 away, and the gun's own
  sound, which carries the shot's noise (1027: 65, radii 2 to 40; silenced effect 2: 0), was not
  heard at all because it is played to its owner as a flat sound. Now each sound uses its own radii
  and a player's own weapon sounds count at his position. [The original sums every sound still
  playing each update; the port counts each once as it starts.]

Confirmed in play after these two. Not checked: the other swaps in the table.
Not ported: the random pitch `AnimProcessScriptCmds` gives these sounds (plus or minus 250).

### Loading screen text shadow (confirmed in play 2026-12-08)

`TextRenderer::draw` lays the text out once per copy: shadow or outline, highlight, then the text.
The inline marker 0xBA switches to the two highlight colours inside `layout`, and it did so in every
copy, so the shadow of a line such as the section loading screen's "Objective: ..." was drawn in the
text's own colours one pixel off. The shadow, outline and highlight copies now ignore the marker's
colour ([INFERENCE] that this is what the original does; its text routine was not read). Not
checked: no capture of a loading screen was made.

### Ledge blocker stays solid while hugging the wall (confirmed in play at both ledges, 2026-12-08)

Reported on `07000005` at the window ledge ('Wall Hug Window', #35): after pressing Action to hug
the wall at its +z end (Bond at -34.4, 37.0, -26.2, read off the new F7 line), one direction plays
the shuffle with no progress and the other drops him out of the mode.

Cause: #325 'WallHug_Blocker2_Windows' is a class 0x3b object hidden by channel 113, the ledge's own
channel (its p3). `Player_Creep` stores 1 in that channel every update and 0 on letting go. The port
wrote it into `ObjectWorld`'s copy only, and `MissionSystem` copies its own table over that copy
every update, so the mission never saw it and the blocker stayed in the collision set. Bond's
capsule hit it (material 64, normal +z) and was pushed 0.12 back each update, more than a shuffle
step moves him. In the middle of the ledge the push was sideways and went unnoticed.

Fix: `ObjectWorld::write_channel` records the player's writes (ledges and wires) and
`MissionSystem::tick` takes them into its table and the NPC side's copy, whose set bits are
otherwise re-imported as sticky.

Checked with a temporary hook (removed) that mounted the ledge at that spot: with the stick one
way Bond now shuffles the 10 units to the far end, steps off there and channel 113 goes back to 0;
the other way he steps off at once at the near end, as `Player_Creep` has it (pushing away from the
wall's end you are standing at lets go). Idle traces on all 21 maps unchanged; smoke test passes.

Not checked: in play; the second ledge (#299, same channel 113) and the wires, which use the same
path. Also added: the F7 overlay shows Bond's position, yaw and substate.

## Engine improvements, from 2026-12-08

Planned with the user: (1) two parity fixes first, below; (2) sound occlusion: a low-pass and level
drop for sounds with no clear line to the listener, scaled by rooms apart, as an optional setting;
(3) per-material bullet impact effects (sparks, splinters, dust), also optional.

### Room environment for audio, and bullet marks on the surface (confirmed in play 2026-12-08)

- `SpSession` called `set_environment(0, false)` except under water, so the audio never had a room.
  `Sound_UpdateListeners` (0x1dd4b8) takes the listener's cel: `SFXSetEnvironment(cel+152, indoors)`
  with indoors = cel flag 0x10000000 or a room value of 20 or more. `parseentity_fixup_entity`
  (0x1d0390) sets that flag from room param 3 and stores param 9 at cel+152 for class 0xC047 (a
  water area 0xC023 gets the underwater marker). `LightZone` now carries `enclosed`, `water` and
  `reverb`, and the app passes them. Effect: outdoor-flagged effects are halved indoors (on
  `07000002` the bank flags 11, including both rain loops 134/135 and the wind loops 41/42), and
  the reverb return follows the room (kitchen 15, dining room 10, security corridor 80).
- Bullet decals stood 0.05 off the surface; now 0.003 with `glPolygonOffset(-2, -4)` while drawn.

Checked: builds, smoke test passes, the outdoor flags and room params read as above. Not checked:
by ear or eye (an `nfgame --shot` after a scripted teleport still shows the start room, so no
capture of a decal was made). Multiplayer's session was not given the room environment.

### Sound occlusion (not in the original; confirmed in play 2026-12-08)

Setting `sound_occlusion` (Settings > Audio > Sound Occlusion, default on; off is the original mix
bit for bit, checked by rendering one effect both ways with `nfplay --wav`). On-foot missions only.

- `AudioSystem::set_occlusion_query`: with a query set, every Positional/Front effect carries an
  occlusion 0..1, asked at start and every 4 updates, eased 1/15 per update. It scales the voice
  gain to `1 - 0.5 m` and sets a two-stage one-pole low-pass per voice whose corner runs from
  8 kHz to 600 Hz (the bank samples are mostly 11-12 kHz, so a higher start does nothing).
  Measured on `SFX_CHR_GENERIC_GUARD_DIE`: m = 0.5 is -4.7 dB overall, m = 1 is -17.6 dB.
- Effects flagged outdoor get m >= 0.75 x how far the indoor halving has eased in, so rain and wind
  dull as well as halve indoors.
- A map emitter heard from inside its inner radius is never occluded: on `07000002` the rain (135)
  and wind (41) are single emitters with radii 87..97, the ambience of the whole courtyard.
- `SpSession::sound_occlusion` is the query: four rays from the listener (source, 1 above, 1.2 either
  side), each stopped 0.75 short of the source. Direct ray clear = 0. A blocked ray scores by the
  number of placements it crosses (`ray_hits` gives one hit per placement; a closed door from
  `moving_meshes()` adds one): 1 = 0.5 (0.6 was a touch too much by ear), 2 = 0.85, 3+ = 1; the four are averaged. Listener and
  source in the same room (`RoomMap::find`) caps it at 0.3: at the start of `07000005` the truck
  below the parapet read 0.66-0.79 before the cap, which is wrong in open air.

Checked: builds, smoke test, the spectra above, values logged at the start of `07000002`/`07000005`.
Not checked: by ear; the cost of the rays (no stutter seen in 1500-frame runs, not timed); guards
behind walls in play. Multiplayer and driving sessions do not set the query.

### Per-material bullet impacts (not in the original; confirmed in play 2026-12-08)

Setting `impact_effects` (Settings > Graphics > Bullet Impacts, default Enhanced; Original takes the
old path untouched). On-foot missions only: `SpSession` passes the art with
`WeaponEffects::set_impact_art`, multiplayer and `nfgame` never do.

- Art: ten 1024x1024 images generated by the user with ChatGPT's image model from
  `art-in/particle-texture-prompts.md`, packed by `tools/art/impacts.sh` (ffmpeg) into
  `assets/ui/impacts.png` (2048x768, embedded like the other UI sheets; layout in the script).
  At upload the transparent texels take their neighbours' colour, so edges do not filter to black.
- `WeaponEffects::enhanced_impact` picks by surface row: metal 5/6 (mark, spark burst, flash, five
  arcing sparks, a 4-frame light through `glow`), wood 3/4 (mark, three splinters, tan dust),
  stone 10/17/18/21 (mark, three chips, dust), glass and ice 15/16 (crack mark, three shards),
  cloth 1/2/20 (the original hole and a little dust), earth, sand, gravel, grass 8/9/11/7 (tinted
  dust, chips on gravel, no mark), snow 12 (white puffs). Water, foliage and none keep the original.
- Marks, pieces and dust are tinted by the cel's ambient (0.25 + 1.5 x mean, capped at 1), since
  the art is drawn fully lit. Pieces are camera-facing quads with gravity, drag and spin, depth
  tested, capped at 400; they do not collide. Randomness comes from its own generator, not the
  game RNG.

- After the first play (2026-12-08: "a tiny bit oversized", and marks "don't render if you're kinda
  far off and on an angle"): marks and pieces about 20% smaller; every decal is drawn 0.4% of its
  distance nearer along the line of sight (capped at 0.3) so depth precision cannot drop it; the
  atlas is sampled with 16x anisotropy and a -0.75 LOD bias. A 13 cm mark 19 units away on a wall
  seen at about 10 degrees is still only a pixel or two wide at 720p.

Checked: builds, smoke test, screenshots of every kind on one wall of `07000008` at four ages.
Not checked: in play; real surfaces of each material (the screenshots forced the material on a
stone pillar); marks on moving doors stay where they were made, as the original's do.

### NPCs appeared a body-height above the floor (confirmed in play 2026-12-08)

Reported on `07000001`: the guards who come in after the second hallway cutscene appear in the air
and drop. Measured with a temporary hook (removed): the four drones enabled at update 2120 stood at
y 7.46 with the floor at 5.34, feet 1.08 up, and settled 0.7 to 1.5 lower about 28 updates later.
`SpSystem::spawn_npc` passed the static's position as `SpawnInfo::feet` and `DroneSystem` added the
stand height (1.03) to it. On the disc a placed NPC's position is about 1.1 above its floor (most of
`05`, `09`, `11`, `14` sampled), which is where the drone's centre rests: it is the object position,
not the feet. Every placed or spawner-made NPC therefore started 1.03 too high; ones that are
simulated from the start had fallen before anyone looked, ones that are hidden until a cutscene ends
fell in view. `SpawnInfo::feet_is_origin` now marks those, and they start at the authored height.
[INFERENCE: the original's create routine was not read; the data's own heights are the evidence.]

After: the same four appear with feet 0.05 above the floor and settle within one update, moving
0.03 to 0.11. Sampled drops on `05`, `11` and `14` are all under 0.13. The idle-player runs differ
on eight maps because guards start fighting about half a second sooner (on `07000001` the idle
player is now killed inside the 12000 updates); none crashes and the smoke test passes. Not
checked: in play; NPCs authored well above a floor, which still fall as far as the data puts them.

### Do guards fire without aiming? Checked, nothing changed (2026-12-08)

Asked after The Exchange: guards hit Bond with guns not pointed at him, and never seem to reload.

- `DroneWeap_Ready2Fire` (0x178c48, `ready2fire`): an aim or fire animation with the weapon raised,
  and the direction from the muzzle to the target within 0.349 rad (20 degrees; 0.524 for ninjas) of
  the drone's facing. It always passes within 2 units, while a fire animation plays, or when the
  drone is dying. The facing is horizontal, so height difference uses up the same 20 degrees.
- `DroneWeap_FireWeapon` (0x178f68, `fire_weapon`): the round goes from the muzzle towards the
  target point plus the accuracy offset, not along the barrel. No routine that pitches the gun or
  the upper body was found by name, and the animation tables vary by previous state, not by pitch.
- Reload: `Drone+0xbbc` counts rounds, each shot takes one, and at zero the Aim*Reload states play
  the reload and refill. Clip sizes by weapon set: 64 for most Exchange guards (set 0x16), 5 for the
  snipers (0x24), 8 or 12 for pistol sets, 10000 for one group.

Measured with a temporary hook (removed) on `07000005`, Bond jumping every 90 updates between two
spots near the gate guards: 39 shots from two guards, all with the facing within 20 degrees of Bond
(30 within 10, 9 between 10 and 19), all in an aim animation. A capture shows the guard shouldering
his rifle towards Bond. Not checked: guards well above or below Bond, snipers, other maps.

### The Exchange truck "looks untextured": nothing found wrong (2026-12-08)

The truck is a script actor, skin `05000005`, nine rigid parts, drawn by the character renderer. Its
body (`020003be`, 39 boxes, none with the environment-map bit) uses 23 textures. The detailed ones
(wood, grille, hazard stripes, wheels) show in a capture. The painted panels use small ramp textures
(16x64 blue, 32x32 red) and near-white ones, so they come out as plain colour. It is lit with the
cel's ambient (57, 70, 86) and the two closest lights from `lights_for(position, 3.0)`; the 3.0 is
the port's fixed radius where `Lights_CalcClosestLights` (0x1cb2e0) takes the object's own sphere,
which for a truck is larger. No reference footage of the original was at hand (the .mov in the
project root is the port). Closed in `bug-track.md` at the user's call.

### Flat-looking sniper rifle (confirmed in play 2026-12-08)

Reported on `07000005`: the rifle taken from the first guard (weapon 36, Winter Covert Sniper, skin
`05000043`) is flat green and white. Its body part 'Case' (`020003e9`) has 38 batches over seven
textures, so it is textured. The port read the environment-map bit (box +0x34 bit 0) from box 0 and
applied it to the whole mesh; with it set, UVs come from the camera axes and every texture smears
into one tone. 'Case' has five boxes: the root (not a leaf) has the bit, its three leaves do not.
`DrawThisBox` (0x1230d8) passes the box it draws to `FillMatrixChainRot` (0x122310), which tests
that box's own flag (0x1224f8), so the bit is per drawn box. `model_envmapped` now requires every
leaf to have it; one-box parts such as the suppressors are unchanged. A capture shows the white
stock and a black scope with its lens. 73 models on the disc are in the rifle's situation (the
validation census of environment-mapped models goes from 876 to 803, updated in `nfdump_chars.cpp`).
Smoke test passes. Not checked: in play; which the other 72 models are and how they now look.

### "Hole in the floor" by the Double Cross kitchen (confirmed in play 2026-12-08)

At Bond -20.3, 6.5, -31.9 on `07000002` (read off F7) a blue rectangle shows in the red carpet of
`room_corry_dining2` (#380). The floor is there (batches 3 and 10, texture 79, y 5.34). The blue is
the sky showing through `room_dining_shadow` (#304): a blended floor-shadow sheet with vertex alpha
around 4/128 that writes depth and lies just above the floor. `LevelRenderer` draws the world list
in placement order with each batch's own state, #304 comes before #380, so the sheet was blended
over the sky and its depth then rejected the floor. Hiding #304 with a temporary hook made the hole
go away, which is what identified it.

Fix: `classify_placements` moves rooms (statics with flag 0x4000, classes 0x47 and 0x23) ahead of
the other world items, keeping the order otherwise ([INFERENCE]: the original's order inside
`View_AddCels` was not read). A capture from the same spot shows the carpet with a faint shadow.
Smoke test passes. Not checked: other maps by eye. `src/render/level_renderer.cpp` also carries
another session's uncommitted texture-override change; only this hunk is mine.

### Weapon handling sounds played at the map origin (confirmed in play 2026-12-08)

Reported again with detail: emptying the shotgun, each shell going in is silent while the rack is
heard. The weapon system does send 477 per shell and 480 at the end (see the next section). Both are
3D effects (tracking 2, radii 2 to 30), as are most reload and clip sounds. The app passed a
position only for events flagged positional, and `AudioSystem` puts a sound with none at 0,0,0. So
these were heard at full volume near the map's origin and faded to nothing 30 away from it, and the
start test for positional effects (level x priority against voices in use) drops a priority 30
effect (477) before a priority 40 one (480). `AnimProcessScriptCmds` (0x1c2104) plays these with
`Sound_Play3D` at the owner's gun. The on-foot and multiplayer loops now give a player's own weapon
sounds his position. Not checked: by ear. `nfgame` and the driving loop were not looked at.

### Reload sounds and ledge controls: looked at, not reproduced (2026-12-08)

Reload sounds (`bug-track.md`, "shotgun"): reload sounds are sound commands (op 1) in each weapon's
reload scripts, fired by `WeaponSystem::advance_anim`. Headless on `07000012` with a scripted
shotgun emptied of its eight shells: sound 477 fires for each shell loaded and 480 at the end, and
the app's audio returns live handles for 477, 478 and 480 on that level. Each level's bank only
holds the scripts and effects of the weapons placed on it (477 is in the banks of Double Cross,
Phoenix Fire and multiplayer only). So nothing wrong was found; which level and gun it happens on
is needed. The scripted `reload` button press did not start a reload in `nfgame`, for the PP7
either; only the automatic reload on an empty clip was exercised.

Ledge shuffle (`bug-track.md`, The Exchange): `Player::creep_update` was compared with
`Player_Creep` (0x1969d0) branch by branch: the strafe action, 0.5 dead zone, end-of-wall dismount,
no reversing until the shuffle stops, the six scripts and the 1.5 speed all match. What is wrong
in play has to be described before anything can be changed.

### Tightrope and ledge music (confirmed in play 2026-12-08)

`Player_Wire` (0x197658) and `Player_Creep` (0x1969d0) each call `Music_Event(13, 1)` at the top of
every update. The music director already had event 13 (`kSneaking`) in its level scripts and clears
events each update, but nothing in the port sent it. `MissionSystem::tick` now sends it while Bond's
substate is Wire or Creep. Not checked: a headless run has no one on a wire.

### NPC chatter (confirmed in play 2026-12-08 on Double Cross and Phoenix Fire)

Reported: chatter works early in The Exchange and not at all for the Yakuza on Double Cross,
Phoenix Fire and others.

Cause: `SpSystem::speak` returned at once unless the level was `07000005` to `08`. Nothing in the
original does that. Decoded by a subagent from `NDrone2_PatrolTalk` 0x13e988, `AttackTalk` 0x13eac0,
`HitTalkExtra` 0x13ed38, `PainTalk` 0x13eeb8, `DeathTalk` 0x13eff8, `SeenPlayerTalk` 0x13f1d0,
`CivilianScaredTalk` 0x13f900, `HeardNoiseTalk` 0x149920 and `NDrone2_SpeechSFX` 0x141b00 (the
port's existing class 2 attack lines matched the decode, which was the spot check):

- Who speaks is the character class (Drone+0xd8). The level id only picks a voice set or adds a
  level's own lines; no level turns speech off.
- `NDrone2_SpeechSFX`: silent for the first 30 ticks, one cooldown per line shared by all NPCs
  (`Drone_SfxInfo`, 346 rows of 32 bytes: effect, facial script, last tick, cooldown), a line with
  a facial script is never played as a plain sound, and a talking NPC is only cut off by pain and
  death lines.
- Four more routines (injured, run for cover, two under-cover ones) can never be heard: they only
  run when a multiplayer flag is set, and `SpeechSFX` refuses when it is.

Ported in `SpSystem::speak` / `speak_line`: patrol (class 3, lines 179 to 183), attack (classes 1,
2, 3, 5 to 7 with their level sets), seen-player (per level), heard-noise (class 1, line 38),
scared civilians (72, and 159 to 161 on Night Shift and Phoenix Fire), pain with the class 16
extra lines, death. Fixed on the way: pain lines for classes 7 to 10 and death lines for 8 and 10
were missing, class 14 had a pain line the original does not have, and class 17's attack lines on
`07000007` were played although they have facial scripts and so are silent in the original.

Checked in the app with an idle player for 5000 frames: on `07000001` a class 1 guard says lines 51
and 53 as he attacks; on `07000011` a class 1 guard says 163 and a civilian 159; every one returned
a live sound handle. Headless `nfgame` has no sound hook, so its runs are unchanged; smoke test
passes.

Not checked: how any of it sounds. Not ported: facial scripts (so lines that have one stay
silent); the second voice set on `07000014` to `16` (bit 0 of the word at Drone+0x108; the first
set is always used); the power station lines on `0700000c/0d` (0x13e770), the sight lines of
classes 5 and 6 there (0x13f420, 0x13f550) and the class 12 conversation on `07000008`
(0x13f688), none of which has a caller in the port; heard-noise's test that no NPC had sight on
the previous update.

### Quitting a mission goes to the mission list (confirmed in play 2026-12-08)

The pause menu's Quit (and the mission-failed page's) returned `QuitToMenu`, which the front end
shows as the start screen. `SpSession::run_menu` and the driving session's `run_menu` now return
`MissionSelect`, the exit already used after the results screen. Closing the window is unchanged.
A mission started with `--mission` from the command line now also lands on the mission list when
quit. Not checked: needs a person at the menu.

### The click that recaptures the mouse fired the weapon (confirmed in play 2026-12-08)

`LocalPad` read the mouse buttons from `SDL_GetMouseState` as soon as it was captured, so the press
that captured it was also a fire press. Now a button that is down at capture, or when the window
regains focus, is ignored until it has been released (`LocalPad::ignore_held_mouse_buttons`); that
covers every loop that uses `LocalPad`. The on-foot mission loop (`SpSession::run_interactive`) also
captures the mouse itself when it starts and when its pause menu closes, if the window has focus, so
no click is needed after a menu or loading screen. Not checked: none of it, a headless run has no
mouse. The multiplayer and `nfgame` loops still wait for a click to capture; the driving loop has its
own mouse handling and was not touched.

### Double Cross garden guards firing before they can see Bond (`07000002`, no longer reproduces)

The user replayed three times on 2026-12-08 and could not reproduce it either. Which earlier change
fixed it is not known.


Headless, with Bond placed at twenty points through the bathhouse entrance and its corridor
(placements #16 and #17, x -36 to -30, z 3 to 13, y 6.9) for 1500 updates each, and idle at the
start for 12000: no guard sights him and nothing is fired. Guard sight tests the level collision and
the moving meshes with the original's flags (`0xa27`), which looked in order. So it needs a state
the headless run does not reach (guards already alerted, a door open, a particular spot).

Added to the app (not `nfgame`, which already had a shorter line): every first sighting prints
`drone N at x,y,z: first sight of the player at x,y,z (d away, tick t)` to the terminal. A replay
of the bug then says which guard, from where, and where Bond was.

### Ceiling guns on `0700000a/0b` (played and confirmed 2026-12-08)

The same class with p0 = 1 (`update_ceiling_guns` in `mission_security.cpp`), now on the same
`GT_Update` states. What changed from the port's own version:

- Coming out (state 0): needs its on channel on (p4, if it has one), its off channel off (p5, if it
  has one) and a target in sight. The port came out on the channel alone.
- The three-second sweep after deploying is gone; nothing like it is in the original.
- Active (state 4): eased aim and a round every 0.1 s along the barrel while Bond is in sight, as
  for the Ronin; sound 1255. The port held fire until lined up. A target in sight is fired on
  whatever the channels say.
- With no target it stays as it points while the on channel is on and the off channel is not;
  otherwise after 0.5 s it eases home for 1.2 s (state 2) and stows (state 3).
- Target test: within 50, below the gun (front half-space of the mount's down axis), clear line
  from the muzzle. The port's test was a fixed height margin.

Kept from the port: the script frames used for the deploy and stow poses (120, 150, 179), and the
blend of the aim direction standing in for the slerp.

Checked with a temporary hook (removed) that put Bond under gun 0 on `0700000a` with its on channel
held: hidden, deploying, firing until Bond is dead, then with the channel off half a second's wait,
1.2 s home and stowed. Idle traces on all 21 maps unchanged; smoke test passes.

Not checked: anything in play. Not ported: its 100 health (the port gives these guns no collision
to shoot), state 6, and the scramble.


## Suspected live bugs hidden by workarounds (from the audit, not confirmed in play)

- Kiko five-second fallback timer when the NPC cannot reach her marker (`mission.cpp`, Omega).
- Rook is sent to a hardcoded position (`sp_states_idle.cpp`, `resume_from_wait`).
- Player teleported through a floor at the Countdown hatch.
- Player-shape overrides: crouch height on `07000014`, crouch touch capsule on `0700000a/0b`, forced
  crouch on handoff.
- Room overlap and portal fixes keyed by room name.
- Drone-only doors with hardcoded offsets on `0700004a`.
- Garage patrol path picked by nearest node.
- Cameras on `0700000a/0b` are probably inert: they are only enabled while their p4 channel is on, and
  nothing placed sets it.
- Destroy sound is read from p4, which the same code elsewhere treats as a filter mask.

## Not classified by the audit

- `0700000d` also needs channel 100 to complete.
- Alarm failure label `0x04000032` on channel 97 has no source in the objective data.
- Pending-alarm music only on `09/0a/14`.
- Vision modes gated to Night Shift although Countdown's loadout also grants item 86.
- Copters also exist on `07000005` (two) and `07000012`; only the Night Shift one is handled.

## Changed but never played

- Countdown armoury door (`07000014` #255, lock channel 46) now starts locked. Nothing placed sets 46.
- Double Cross 3 secret bedroom door should stay shut until the picture trigger, then open.
- The Exchange guard room should stay locked until its fuse box is lasered.
- Monitors on `01/02/0a/12` now show camera feeds instead of acting as switches.
- Inverters on `07000006` and `07000012`.
- Lifts and couplings since the hold frames were moved to script data (values are identical).
- Section changes other than Phoenix Fire offices to shaft and Delta to Omega were not reproduced
  headlessly; the user's playthrough of the mission chains found no problems.

## Likely links between `bug-track.md` and the audit (guesses, none investigated)

- **Models turned 90 degrees in the Double Cross garden (the bridge).** Same family as four separate
  "inverse of the editor rotation" fixes: locks, some doors, Countdown consoles, and Omega's gantry cels
  (`level.cpp`, keyed on a chunk hash, flags `0x8019` and a model-name prefix). Probably one placement
  rule that has only been patched where someone noticed.
- **Glass that will not break, or vanishes.** Audit items 7 and 10: Destroy params are only read
  correctly for listed Countdown instances, the impact filter (p4) is read as a sound id, and Break /
  Destroy script entities are only handled inside the gondola script.
- **Garden enemies and the sniper firing before Bond is visible.** The audit found line-of-sight applied
  per level rather than always (sensors), an uncited castle-approach alert in `sp_system.cpp`, and a
  per-level AI visibility volume tweak in `sp_placement.cpp`.
- **Ronin turrets tracking through walls with no spin-up.** `mission_ronin.cpp` is one of the level-gated
  object classes; no line-of-sight test or spin-up was seen in it.
- **Enemies without guns in cutscenes.** Held weapons are attached in the drone renderer; cutscene actors
  are drawn by the script player, which has no such attachment.
- **Chatter missing for some factions.** Voice set is NPC param 9 and the sound bank is chosen per level
  (`sound_archive.cpp`); the audit marked that table as faithful without checking its coverage.
- **Tightrope music.** Music triggers were not audited; pending-alarm music is gated to three levels.
- **Click to recapture fires the weapon.** The run loop captures the mouse on a button press and the same
  press appears to reach the weapon input.

## Lighting and rendering, unverified

- Real gunshot and explosion lights were only exercised with a test light.
- Split-screen with two or more views on the enhanced path.
- The island sea seen from the air.
- Light blocking by walls counts as working in logs but was never photographed.
- Enemy and traffic cars are still matte; dynamic lights and surface detail are not on the driving
  renderer; `nfgame` and `nfview` are still on the classic path.

## Working with two agents in one checkout

- Do not amend pushed commits. A previous amend added about 470 `.cache/clangd` files and diverged the
  branch; `.cache/` is now ignored and a local `backup/amended-lighting` branch still holds that state.
- Commit unrelated work separately so each side can be reviewed and reverted on its own.

### Alpine Escape: shutter roll-up and gun sight (uncommitted)

- The garage shutters (`NOBG_garage_rollup01`) play their authored key tracks: eight slats on 16 frames at
  15 per second, rolling up under the ceiling. The port used to slide the whole door straight up through
  the roof. `AlpineEscape::shutter_frame` replaces `shutter_lift`; `TrackRenderExtras::shutters` holds the
  slats by instance. One slat per shutter is still missing: its only draw packet belongs to a neighbouring
  object and is rejected by the bounds check, so the real geometry has not been found.
- Aim assist no longer turns the view. The sight slides from the screen centre onto the locked soldier and
  shots go to the target. Cone sizes (acquire about 12 degrees, release about 16) and the slide rate are the
  port's; the original's assist has not been decoded. Checked with screenshots only.

### Alpine Escape: shot triggers and the castle gate (uncommitted)

- `ScriptRuntime::shoot` is the segment pass (`0x22def0`): a shot segment fires every enabled trigger of
  the shot types (`0xC0` for the player) whose shape it crosses. The geometry is written out here, not
  transcribed from `0x22e3a0`. The gun's hitscan line and each grenade step are offered.
- The gate as the script has it: the gate cut starts the leaves closing (`EPathChangeThrottleStatic`,
  target 0.12) and enables trigger 104, a small box by the left hinge. Shooting it (`el#105`) sets the
  throttle to zero, passes objective 2900, awards 20000 and sets the sled to 0.8, and the sled runs through
  the part-open gate with no stop. If the sled reaches trigger 256 (x = 1604) first, the control is
  disabled and the hold with timed reinforcements begins (stage 14). The port now does both: leaves close
  over `kGateCloseSeconds` (12 s, the port's number; the path speed is not read) and stop when shot.
- Leaving the hold is still the port's grenade-on-the-gate. The script's own exit is stage 16 (`el#364`,
  which plays animation type 20 on both leaves); nothing in the script calls stage 16, so game code must.
  Not decoded.
- Checked with a traced run in which a shot was forced onto trigger 104: the list ran, the hold was
  skipped and the bridge cut followed. An idle run still stops at the gate. Not played.
- Other shot triggers now fire as well: 245 (garage yard, `el#246`), 265 (`el#266`, enabled by 266) and
  123 (the grate, `el#124`). Their `EKillAIElement` lines act; their animations and
  `ESpawnExplosionStatic` are not drawn yet.
- Note for smoke tests: in zsh an unquoted `$a` holding `alps --checkpoint gate` is one argument, which is
  why two earlier checkpoint runs appeared to fail.

### Alpine Escape: scripted props, explosions and blast triggers (uncommitted)

- **Scripted props.** `EPlaySystemAnim(type, 8, instance, ps)` now plays the authored tracks of the
  lookout tower (3343), ammo shack (3390), propane tank (3387), gondola (3688), gate control (3393) and
  castle shed (3339). `TrackRenderExtras::scripted_props` holds every piece of the placed variant's bind
  table; `AlpineEscape::prop_frame` gives the frame. Bind-table byte +12 bit 0 marks a piece hidden until
  the animation plays. The swap rule is inferred from the six props' data, not read from code: hidden
  pieces appear, and an intact keyed piece whose track never moves disappears (the body the debris
  replaces). On the tower this hides three static pieces; whether that is right is not known.
- The fourth argument is a particle system (`ps`) and is not read. The tank gets the port's fireball in
  its place; nothing else does.
- **Blast triggers.** Type `0x10` triggers sit on the barrel clusters by the tower (90) and the ammo
  shack (226, 268), so the second object pass is taken to be explosions. `ScriptRuntime::blast` runs it;
  barrel detonations and grenade bursts offer a blast of radius 1 (the port's number). Staged explosions
  (helicopter, bridge, garage) do not, so the non-once `0x0411` triggers in the ravine are not set off
  twice.
- **`ESpawnExplosionStatic`** draws the port's fireball and medium explosion sound at the trigger's
  position, with no damage and no trigger firing. Its other arguments are not decoded.
- The hill shack's hand staging in the renderer is gone; without the script (checkpoint starts) it shows
  the settled wreck once the port's own flag is set.
- Checked by forcing shots in headless runs: the tank, the ammo shack (via its barrels) and the tower
  (via its barrels) all break up on their tracks. The gondola, gate control and castle shed were not
  looked at. Not played.

### Alpine Escape: damage, win, the grate, and dead script (uncommitted)

- `EDamagePlayer(800)` is applied as 10 on the port's 100 scale (800 of 8000). Confirmed arriving in a
  headless run at the drain grate.
- The drain grate follows its trigger pair: shot (trigger 123) it breaks with no harm; driven into
  (trigger 124) it costs the 800. `grate_broken_` is set when trigger 123 is disabled.
- `EPlayerWin` ends the mission (`trail_end()`), alongside the port's own end stage.
- **Correction.** An earlier version of this section said `SRuleDifficulty` never fires and that stage 16
  is never entered. Both were wrong, and a playthrough on the PS2 showed it. The rule classes are not in
  type order in the code: the factory's jump table (`0x3979a0`) sends type 11 (`SRuleCollision`) to the
  class whose test is `return 0` (`0x20aec0`), and type 13 to `0x20aa20`.
- **`SRuleDifficulty`** (test `0x20aac0`): the parameter is a mask over the manager's difficulty word
  (+952): bit 0 easy, bit 1 medium, bit 2 hard. So 3 = easy or medium, 4 = hard, 1 = easy, 6 = medium
  or hard. Implemented; `ScriptRuntime::set_difficulty` takes the mission's difficulty.
- **Props own event lists.** Every article group can hold `el` lists of its own (`Castle_Door_Left` 14
  events, `ammo_shack` 25, `LookOutTowerExplosion` 18, `CastleShed` 33, `BigBridgeExplosion` 35 ...). The
  runtime only loads the mission group's. `Castle_Door_Left` `el#4` is `event 130` then `ECallStage(16)`:
  the door calls the gate-opening stage when it is destroyed. How a prop's lists are bound to its
  damage states is not decoded.
- **The castle gate, three ways** (confirmed on the PS2 by the user):
  1. Shoot the control (trigger 104) before x = 1604: the leaves stop and the sled runs through.
  2. Blow the closed gate up: the door's list calls stage 16 (`el#364`: objective, timer 4 stopped,
     speed 0.8). The port's grenade hit now calls `ScriptRuntime::call_stage(16)`.
  3. Thirty seconds into the hold, stage 20's difficulty rules order the helicopter (element 48) to fire:
     command 49, at the gate, on easy and medium; command 50, at the ground just short of it, on hard.
     The port lands a strike on the gate `kGateRocketSeconds` (2 s, the port's number) after command 49
     and calls stage 16. The helicopter and rocket are not drawn. Command 50 is not handled.
  A headless run with no input now finishes the mission by way of 3.
- **Speech and cutscene audio** come from the script's `EStreamEvent` lines when it runs: `speech` and
  `NIS` streams play `<name>.asf` from the mission's speech bank. `garagedeux` (56 s) is the whole
  garage scene, Zoe hot-wiring the sled included; `roadcrash` (12.4 s) is the road collision. The port's
  hand-picked lines are skipped with the script, except the token jingle and `snowcave`. `music` streams
  (`nointro`) are not handled here.
- Seen in the data, not built: the road "explosion" is a staged collision (trigger 207 plays `roadcrash`;
  the splines `path_CollisionSnowMobile`, `path_CollisionCamera1/2` belong to it); enemy sleds are
  kind-1 AI elements of two models, `small_snowmobile` and `supersnow`, whose records differ in the
  words at +0x7C onward (1 against 2, the likely rider count).

### Alpine Escape: enemy sleds from the script (uncommitted)

- **Who and when.** On a fresh start the hand-placed sleds are gone. Every `small_snowmobile` /
  `supersnow` AI element (kind 1) the script uses becomes a dormant sled: 0, 1, 2, 22, 25, 26, 36, 46, 47,
  55, 57, 58, 59. `EActivateAIElement` wakes them, so the difficulty rules now pick the first wave: three
  single-seat sleds on easy (0, 22, 46), two-seat `supersnow` in their place as it gets harder (55, 58,
  57). Health is the record's +0x4C (800; 400 for the head-on rider) on the soldiers' scale.
- **How they leave.** Sleds are offered to the triggers as AI vehicles (type `0x8`). Trigger 188 at the
  drain grate (`0x042b`, no player bit) kills the whole first wave when one of them reaches it; 242, 251,
  252, 272 and 273 are the same kind. `SRuleDeath` on element 1 (the head-on rider) now sees a real death.
- **Where they ride is still the port's.** Each element is given one of the old lane/lead patterns along
  the player's trail. The original's vehicle AI (`AICo` commands, wake distance, own routes) is not
  decoded. The forest pair leave on routes of their own in the original; here they are retired when the
  forest ends. Gun damage to the player is also the port's tuning: the sled records carry accuracy 0, and
  the riders' records and the gun's rate of fire are not decoded.
- **Not built:** the van and car of the road collision (elements 21 and 4), the helicopters as script
  elements (3, 29, 48). (The two-seat model, its gunner and the riders' guns came later; see the end of this
  file.)
- **Bug fixed:** the sink for script sounds was cleared right after the trigger pass, so events fired
  later in the tick (by shots, blasts and now enemy sleds) lost their sounds and their `EKillAIElement`
  lines did nothing. The propane tank's three kills and its sound were among them.
- **Balance note:** a headless run with no input now dies near x = 2150, because sleds live from their
  wake to their retirement and nobody shoots them. A run holding fire completes. Not played.

### Alpine Escape: riders (uncommitted)

Two decodes of DRIVING.ELF are kept as written, in `docs/driving-riders.md` and `docs/driving-vehicle-ai.md`
(function names from DRIVING.SYM). Their data claims were checked against the level's records; their
code claims were not re-read line by line.

Built from them:

- **Crew records.** AIEl +0x7C is the crew count and each rider is a 32-byte record from +0x80: seat type
  (14 the armed rider of a single-seat sled, 16 the driver and 15 the rear gunner of a two-seater), weapon
  (+8, 1 = `ssmg`), damage modifier (+0xC), accuracy (+0x10), health (+0x14), range class (+0x1C). The
  word once read as a sled's "hp" at +0x90 is rider 0's accuracy.
- **Three targets.** A shot that crosses a rider goes to the rider even when the sled is nearer
  (`RayShell::ConsiderVictim` 0x19a548); otherwise it hits the sled. Riders are capsules of radius 0.35
  with a head zone worth six times the damage (`Human::ApplyDamage` 0x17f6c0). At the gun's 30 a hit: a
  single-seat rider (150/155) falls to 5 or 6 body hits or one head hit, a gunner (150 to 350) to 5 to 12,
  a two-seater's driver (1000/1200) to 34 to 40, and the sled itself (800) to 27. Seat positions and the
  seated height are the port's.
- **Who dies, what follows.** Rear gunner: the turret stops and the sled drives on. Rider or driver: the
  sled is disabled. In the original a disabled sled coasts to a stop; here it runs the port's wreck
  sequence and the script sees it dead.
- **Their shooting.** Single-seat: the rider fires like a soldier on foot, once every 60 ticks inside 75
  units, with his own accuracy (20 to 60) and 10 points. Two-seat: the vehicle's turret fires single
  shots at the interval of its AICo command (+0x64: 0.1, 0.2 or 0.8 s) with that command's damage
  modifier (+0x94: -50 to 0, so 5 to 10 points), accuracy the difficulty bonus alone (0 / 12 / 25); two
  late sleds start with the gun off until commands 26 and 44 switch it on. The port's invented sled
  damage is gone for script sleds. Not modelled: the rider's +-120 degree arc, shots per fire animation,
  the turret's traverse and arc, whether a single-seat sled's own machine gun also fires.
- **Not built:** the gunner's figure and the two-seat model on screen, the injury animations
  (`S_SM_D_Inj*`, `S_ESSM_D_Inj*`, `S_ESSM_G_Inj*`; hits set `hurt_at` for them), coasting wrecks.
- **Routes.** Per the vehicle decode each sled's default command is "navigate 4" with its own route id
  over tagged road segments, speed by attack mode 13, 14 or 15. Not built; the sleds still ride the
  port's patterns.
- Checked with headless runs: firing and idle runs both complete on easy, a firing run completes on
  hard, and a tally showed single-seat riders dying in 5 hits and drivers in 34 to 40. Not played.

### Alpine Escape: enemy sleds on their own routes (uncommitted)

- **Tagged routes.** A road segment (`rs`, 100 bytes) with flag `0x8` at +80 belongs to the route in byte
  +90, in the order of the halfword at +84 (the next halfword counts down). Alpine Escape has routes 2,
  6, 7, 11, 12, 13, 14, 17, 23 and 28 besides the player's road (0); each is one clean chain. The first
  wave's three (2, 7, 17) all end at the drain grate, 14 runs toward the player for the head-on, 13 and
  28 end at the two forest kill triggers, 6, 11 and 12 at the late ones.
- **Commands.** Waking a sled applies its default AICo command (AIEl +0xF8) and `EAICommand` replaces it;
  a repeat of the command in force is ignored, as in the original. `AlpineEscape::set_command` holds the
  fourteen sled commands' route, attack mode, speed limit, start speed, min distance, scaler and turret
  settings as a table copied from the level's records (the host does not read `AICo` itself yet).
- **Speed** follows `AIGroundVehicle::DoAttackMode` (0x12e808). Mode 13, read again by hand: on a route,
  a sled whose forward is more than 45 degrees off the direction to its target drops to 0.6 of the
  target's speed (so one that gets ahead lets the player catch up); inside the min distance it holds 0.8
  of the target's speed when the target is ahead, else pushes on; beyond it, it runs at up to its limit.
  Modes 12, 14 and 15 are as the decode describes them. Left out: rams, the `1.25 x (two lengths)` floor
  on the min distance, mode 15's difficulty factor and smoke timer.
- **Movement** is along the route's centre line, snapped to the ground. The original steers a physical
  sled at a point kept ahead on the route, with lane choice and collision avoidance; none of that is
  modelled, and the rate at which a sled gains speed (10 a second per second) is the port's.
- The head-on rider now waits at its spawn until command 3 (3.8 s into stage 2) sends it down route 14.
  The chalet pursuer (element 2, a spline command) keeps its old staging. The hand-made lane patterns and
  the forest pair's early retirement are gone for script sleds.
- Checked with a traced run (sleds settle 12 to 15 units from the player and reach their kill triggers),
  one screenshot of the first wave, idle and firing runs on easy and an idle run on hard, all completing.
  Not played.

### Alpine Escape: bomb countdown cut from the script (uncommitted)

- The countdown cut used to start when the exit shutter opened and last 1.8 s. In the script it starts
  when the sled crosses trigger 223 on its way out (`el#224`: letterbox, `EPlayCameraSpline` on
  `path_BombCamera` with field of view 25, timer 3 set to 1 and started, stage 13) and ends at trigger 224
  (`el#225`: `EEndCameraAnim`, speed 0.8); trigger 222 then blows the garage. Stage 13 beeps and plays
  the bomb's display animation at timer 3 = 1, 2, 3, 4 and every quarter second to 6.
- The port's cut now follows those events: 46.0 s to 49.8 s in a traced run, detonation at 50.35 s. The
  camera still moves along the port's own line rather than the spline, and which digit the display shows
  at each beep is not decoded (it is set to reach zero as the cut ends). The port's staged beeps are off
  with the script; the script's own `SFX_timerbeep` plays.
- **Prop animation rate.** `an` records carry the bytes `0f 02 01 xx` at +12 in every article; 15 a second
  is consistent with the motion itself: the garage's highest piece rises about 12 units, which is 3.1 s
  of flight under gravity against a 3.4 s track. No evidence was found that the tracks should play
  slower. `ESetSimRate` (0.6, 0.7) appears only on two triggers that start disabled.

### Alpine Escape: sky (uncommitted)

The diagnosis is kept in `docs/driving-sky.md` (its scratch screenshots are not kept). Applied from it:

- **Sky geometry.** In this track a primitive's setup CALLs the packet stored before it; the port read the
  packet after it. For the two sky models (`sky01_G` dome, `sky02_G` cloud cap) the linked decoder is now
  used, which restores the top of the dome and the cloud layer's outer ring and stops a barrel's packet
  being drawn as sky. Checked in a screenshot looking up at the gate: the grey saw-tooth hole is gone.
- **Palettes.** `read_palette` stopped at the named entry count, but the record stores more slots in
  raster order (`sky3`: 49 named, 56 stored), so some texels decoded to transparent black. All stored
  slots are read now. Three on-foot levels render byte-identical before and after.
- **Cloud scroll.** The cloud layer scrolls 0.00007 of its texture per 60 Hz tick, as its microcode does.

Not applied, and the larger finding: **the whole track is read one packet late, not just the sky.** With
every model switched to the linked decoder in a scratch build, the white castle walls become stone and a
missing tree and shed door appear, but the garage shutter draws differently and the work-arounds that
compensate for the shift (the terrain reassignment block, `floor_packets`, the `CHAL_Door3Ext`, `bomb` and
`DrainPipe` borrowings, the bounds checks that reject "neighbouring" packets) would each need retiring and
checking. This is very likely the root of the map's remaining visual faults, including the missing
shutter slat. Also not applied: removing the ambient tint from the sky (inferred, and it changes the look).

### Alpine Escape: the game's explosion, tracer and muzzle flash effects (uncommitted)

The decode is kept in `docs/driving-effects.md`. Built from it:

- **Explosions** are effects from the GFX gallery (`MISC.VIV data\gfx\data\sav_gall1.gal`), drawn with
  cells of the particle atlas `MAIN` (`MIS3.VIV data\render\sav_partic01.ssh`): painted fireballs
  (`ex10`, `exp6`, `exp2`, `exp1`), smoke (`Isk1`, `puff`), sparks (`bla1`). `ParticleSystem::spawn_effect`
  emits and simulates them as the original does (per tick: `pos += vel`, `vel *= drag`,
  `vel.y -= gravity x 127 / 4096`; size from start to end; colour through three A,R,G,B keys; alpha
  blended, or additive with flag 0x200) and `ParticleRenderer` draws them as rotated camera-facing quads.
- **Three effects are carried, as tables copied from the gallery**, since the port does not parse `.gal`
  yet: `snowspecificexplosion` (script explosions of kind 9, barrels, grenades), `Ex_Small` (kind 0) and
  `snowbridgeexplosion` (used here for the garage and the bridge by size). Not carried: `Ex_Small2/3`,
  `snowptanksideexp`, the props' own `ef` effects (event 33), velocity-aligned streak emitters, debris
  chunks, glares, the dynamic light and camera shake.
- **Alpha is as read**, file value over 512, so a sprite is at most half opaque. The vertex program was
  not read; if explosions look thin against the original, doubling `kEffectAlpha` is the first thing to try.
- **Tracers**: one shot in three leaves a bullet streak, an additive quad of `otrc` (`common.ssh`) 2.5 m
  long and 0.028 m wide running to the hit point at 130 m/s, tinted 210, 140, 45. From the gunner's seat
  it is a short fleck converging on the sight. It starts from the port's old origin under the camera, not
  from the gun model's two barrels.
- **Muzzle flash**: an additive starburst (`flb1`, `flb2`, `fla5`, a new one and a quarter-turn each
  frame) that shrinks by a quarter each tick. Where it sits on the port's gun model is the port's.
- `EPlaySystemAnim`'s fourth argument is a slot in the track's table of placed instances, not a particle
  system (an earlier note here guessed otherwise).
- Other missions fall back to the old procedural burst when their archive lacks the atlas.
- Checked in screenshots: the garage explosion is a fireball with the debris flying through it, and the
  flash is a starburst. A tracer was confirmed created but not picked out in a still. Not played.

### Alpine Escape: the whole track read from the right packets (uncommitted)

- **Root cause.** In `snow1a_mis3` a primitive's geometry is the packet its setup CALLs, the one stored
  before it (as in the tracks with authored draw lists). The port read the packet after it, so every
  model drew its neighbour's geometry; most of this track's special cases were patches for that. The
  linked reading is now used for the whole track (`all_linked` in `build_track_scene`, chosen by the
  presence of `sky01_G`), and the terrain reassignment block, the chalet `floor_packets` table and the
  `CHAL_Door3Ext`, `bomb` and `DrainPipe` borrowings are skipped under it.
- **What changed on screen** (screenshots, old against new): the chalet gains its balcony balustrade,
  stained-glass windows and terrace lattice; the castle's white slabs become stone walls; bare trees, a
  door awning and a shed door appear; the garage shutters are complete (the missing slat was this).
- **Bomb display.** With the right packets, part 8 is the case and parts 9, 11, 13, 14 the quads for 03,
  02, 01, 00; the old numbers (8, 13, 12, 10) were the same quads one packet late.
- **Other tracks are unchanged** (paris, alps2, underwater, jungle1 to 3 and race render byte-identical
  with and without the change). underwater, the jungle tracks and race still use the old reading and may
  have the same fault; each needs the same check before switching.
- Still in place and now suspect: the bounds checks that reject "neighbouring" packets, and any other
  per-article exception in `build_track_scene` written against the shifted geometry.

### Alpine Escape: fences that smash (uncommitted)

- The road fences the sled breaks (`fence_00_Smack`, `fence_00_l_Smack`, `fence_05_l_Smack`) are scripted
  props now. The script wakes each (`EWakeupSmackable`) and smashes it with `EPlaySystemAnim` type 4 from
  a trigger the sled crosses: five on the port's route (instances 3660, 3663, 3582, 3585, 3587).
- On a smash the intact piece goes and the broken pieces appear. Type 4 hands them to the original's
  physics, which is not decoded; here they are tossed along the sled's travel and come to rest (the
  renderer's `prop_push` branch). Other smackables (crates, barrels, lights, the wider fence set) are
  still static.
- Checked in a screenshot of the first fence (rails thrown aside during the road cut). Not played.

### Driving characters: the game's own models and animation

Research write-ups: `docs/driving-animation.md` (the EAGLAnim format, rider, guest and soldier behaviour)
and `docs/driving-actor-models.md` (the skinned model format). New engine code:

- `src/assets/eagl_anim.*`: skeletons (`data\actors\skeleton\Nskel.o`), animation banks
  (`data\actors\anims\<bank>.dat/.rel`), sampling, a 20 fps player with the 0.25 s cross-fade, and bone
  and skinning matrices. `nfeagl` lists, dumps and checks them: 14 banks, 241 clips, every quaternion
  within 0.003 of unit length. Keyed channels have one more key than the first reference decoder read.
- `src/assets/eagl_model.*` and `src/driving/actor_render.*`: the actor models
  (`data\actors\models\<name>N.dat/.rel`), their textures, and a GPU-skinned renderer. `nfactor` renders a
  model in a clip's pose; its images of `h_snow1` and `p_fjack1` match the research proofs.

Used so far, in Alpine Escape:

- **Enemy riders** are the game's `h_snow1` with clips from `sm` (single-seat) and `essm` (the two-seater's
  driver and gunner): idle loop, a random injury clip restarted on each hit, and on death the thrown-clear
  clip `S_SM_D_Sniped0/1` (shot) or `S_SM_D_Explosion0/1` (sled destroyed). The two-seater's crew stay
  aboard (`S_ESSM_G_Death0`, `S_ESSM_D_InjLong`).
- **The thrown body** follows the decoded motion: a quarter of the sled's velocity plus up to 1 sideways
  and 6 up when shot, the whole velocity plus up to 2.5 sideways and 10 up when blown off; gravity 13,
  horizontal drag 0.5 a second, a bounce keeping 0.25 of the horizontal and 0.3 of the vertical speed.
- Port's own numbers: the seat height on the sled (0.80; the model's seat markers are not read), the
  gunner's seat 0.8 behind, the height a body rests at, and the light on the figures.
- Not done: fire animations, the dropped gun, the two-seat sled model, lower-detail models at distance,
  foot soldiers and chalet guests (still the borrowed on-foot figures), Bond and Zoe.
- Checked in screenshots: riders sit on their sleds in the idle pose, hands forward. The death clip on a
  thrown body was not caught in a still. Not played.

### Chalet guests and foot soldiers: the game's own characters

- **Guests.** The four hand-placed standing figures are gone. Six seated guests come from the road network's
  special segments, each with its own model, texture, looped sitting clip and reaction clip (bank `slp`). A
  guest reacts when the original's vehicle-threat test fires for the player's sled, so the three couples go off
  one after another as the sled crosses the room. Seen in screenshots: the mid-room couple seated at the bar,
  then on their feet as the sled arrives. Not seen: the two guests who dive (ids 1 and 4, by the window).
- **Soldiers.** Every soldier on foot is the snow-trooper model with the `fsmg` / `fsb` / `fs` / `mefs` clips:
  scripted entrance, ready stance, fire, injury by zone, death by zone or blast, corpse left lying. Head shots
  kill outright, as in the original. Seen in screenshots: two soldiers in stance in the garage yard, bodies on
  the snow later. Entrances, injuries and blast deaths were not caught in a still.
- Port's own or missing: see docs/driving-animation.md sections 3 and 4. No weapon models. Checkpoint starts do
  not run the script, so their soldiers have no entrance.
- Runs: firing run from the garage completes; hard, six checkpoints, alps2, paris, underwater all exit 0.

### Soldiers' weapons

- Soldiers on foot hold the game's own machine gun or bazooka model on the right hand's weapon bone, and drop it
  when they die. Seen: the gun in the hands of the soldier behind the car in the garage yard, and in the tool's
  render of a fire clip. The dropped gun on the ground was not looked at.
- `nfactor` takes `--weapon=<name>` to show a weapon (untextured) on a posed character.
- The bazooka's rocket is not drawn. (Riders' guns came later; see the end of this file.)

### Foot soldiers on the original's state machine

- Script soldiers now run the original's states on the clips: arm when in range, turn with the turn clip, fire
  a clip at a time with one shot per Fire event, reload after 25 fire animations, run out of a sled's path
  (only the soldiers the data marks), duck or side-step when aimed at (only those the script names), unarm
  when out of range. Chalet guests also react to gunfire and blasts.
- Checked by trace only: entrance -> armed -> bursts, reloads, turn clips and injuries all occur and the aim
  error stays small. Not seen in a still: a turn, a reload, a run, a duck or a side-step.
- **Damage is several times higher** than the old one-shot-per-burst. The hold-fire test run from the garage
  now ends "vehicle destroyed" at x 2207 (it used to complete): about 77 of the sled's 100 points go in the
  garage yard, where the test bot leaves some soldiers alive for the whole wait.
- One soldier's entrance (`Hide2RTFR90`, by the garage door) carries him out of the place he was visible in
  before; whether that is right was not settled.
- Runs: six checkpoints, alps2, paris, underwater exit 0.

### Enemy sleds: the two-seat model, its turret and gunner, and the riders' guns

- **Two-seat sleds** are drawn as `supersnow` (the model Bond rides) with the driver seated inside and the
  gunner standing at the gun on the rear deck. Seen in a screenshot of element 25 in the forest: both figures
  in place, the gunner turned to face Bond's sled with the gun in front of him.
- **Seats** come from the models' own markers (`AIC_ESNOW_POS`, `AIC_EVDRI_POS`, `AIC_EVGUN_POS` in the `.atr`
  files) added to the body part's place in the model's bind table. That reading puts all three figures on their
  seats; the link was not traced in the game's code. The single-seat rider now sits at the back of his sled,
  0.8 behind where the port had him.
- **Turret.** The gun's angle follows `AIGroundVehicle::TurnTurret` (0x12f170): 0.005 of a turn a tick (1.8
  degrees) towards the target the short way round, no arc limit (`supersnow.atr` sets no `TURRET_RANGE`), and
  it fires only once it sits exactly on the bearing. The gunner is turned to face along it
  (`AICharacterEnemySSnow::DoAiming` 0x120160 calls `ActActor::RotateActor`). The port swings the gun about
  the gunner's post; which axis the original turns it on was not read.
- **Single-seat riders** hold the game's machine gun and run `AICharacterEnemySnow`'s states on the `sm`
  clips: `Relax2RTF` when Bond comes inside 75 units and within 120 degrees of where the rider faces, one fire
  clip every 60 ticks (`Fire0`, `Fire1`, `Fire2`, `Fire3`, `Fire0` at random; always `Fire0` while the gun is
  more than 2 degrees off), `RTF2Relax` when Bond leaves. Each Fire event of a clip is one shot rolled with the
  rider's accuracy: 8, 5 and 10 shots for `Fire1` to `Fire3`, none for `Fire0`. The gun is let go at the death
  clip's DropWeapon frame. Seen in a screenshot: two riders with the gun raised and pointing ahead.
- **Aim is approximated.** The original overrides the orientation of two bones every tick
  (`DoAiming` 0x11ead0): the neck turns 3 degrees a tick towards the target within 90 either side and blends in
  and out over 20 ticks for random spells up to 3 seconds; the right shoulder swings 2 degrees a tick, between
  -70 and 120, until the weapon points at the target. The override matrices are a fixed tilt (25 degrees for
  the neck, 100 for the shoulder) times a turn about a fixed axis ((0, 0.57, -0.82) and (0.1, 0.2, -0.4)). At
  angle 0 the neck's matrix matches the clips' neck within 2 degrees, so the override is a model-space
  orientation; how the turn composes with the tilt was not settled. The port keeps the rates, limits and
  timers and turns the head and the gun arm about the vertical instead. Not seen in a still with Bond off to
  one side.
- **Damage went up again.** A rider used to land at most one shot a second; a fire clip now carries up to ten.
  Not played.
- **`--difficulty` now applies to `--drive`** (1, 2 or 3, as for missions on foot). Before this the flag was
  ignored there and every driving run used the saved setting, so earlier notes of "hard" headless runs in this
  file were runs at whatever that setting was.
- Not done: bump and lean clips, lower-detail models at distance, the bazooka's rocket.
- `nfdump <gamedir> drive-vehicle <level> <car>` prints a vehicle model's parts, bind table and seat markers.

### Script vehicles on their splines: the road collision and the helicopters

Research notes for this are in docs/driving-missions.md ("Spline control, the road collision, the
helicopters").

- **Spline vehicles.** AI elements whose command is "follow a spline" (navigate 5) are moved the way
  `RPathHandle::Update` (0x1b14b8) moves a path: time advances 30 path units a second times a throttle that
  eases towards the wanted one, a finished path hands over to the next (`ESetNextAISpline`) or holds, and the
  pose is the path's own keys with no ground snap. Handled events: `EActivateAIElement`,
  `EDeactivateAIElement`, `EKillAIElement`, `ESetNextAISpline`, `EPathSetDesiredThrottleStatic`,
  `EPathChangeThrottleStatic`, `EPathSetTimeStatic`, `EAICommand`. They are offered to the script's triggers
  as AI vehicles, since several triggers are there for the helicopter to cross.
- **Road collision.** `EControlToSpline` puts the sled on `path_CollisionSnowMobile` (key poses, not the
  port's trail follower); the van (element 21, `paris_bombvan`) and the 4x4 (element 4, `junglesnow`) run
  `path_CollisionTruck` and `path_CollisionSUV`; the view is `path_CollisionCamera1`, then
  `path_CollisionCamera2` from 8.4 s. The script's own events end it: both vehicles killed with six explosions
  at 9.2 s, sled released at 9.7 s and set down where command 43 puts it, outside view ended at 10.0 s. Those
  times came out of a traced run and match the script's. Seen in three stills: the truck alongside the sled,
  the truck slewed across the road with the 4x4 coming up it, and the sled arriving past the fire.
  Not done: wrecks (the van vanishes under the fireballs as in the script; the 4x4 stays as it was until
  trigger 72 removes it), the van's window gunner, wheels turning.
- **Helicopters.** With the script running the helicopter on screen is element 48 at the gate
  (`path_STDHeliPreGate`) and element 29 from the bridge on (`path_HeliPath`, then the paths the script chains:
  post-bridge, chalet, post-chalet, cave jump), at the throttles the script sets. The port's invented strafing
  runs are off in script mode. Rockets are the script's: each attack-10 command names a fixed point, and one
  goes when the point is within about 32.5 degrees of the nose (`AIHelicopter` 0x138b88), at most one every
  half second. Its blast is offered to the script's blast triggers, which spawn the snow bursts there.
  In a traced easy run three of the ten ravine orders and both late ones produced a rocket; the rest were
  replaced by the next order before the nose came round. Whether the original fires more is not known.
- **Gate.** Command 49 (easy, medium) is now a rocket from the helicopter itself; it destroys the gate when it
  lands. Command 50 (hard: rockets without limit at the held sled) is handled, and is cancelled as soon as the
  helicopter reaches trigger 191.
- Port's own: the rocket's speed (55), what a rocket does to the sled (4 points inside 3.2 units), free
  flight to a point (a straight glide at 20 a second), the size a helicopter is offered to triggers at, and
  two guards against a stuck scene: a rocket order older than 4 seconds fires whatever the heading, and a
  counted rocket still owed survives a "fly to a point" command. In the traced run the gate rocket went by
  the first guard (the nose was just outside the cone).
- Left as staged by the port: the bridge scene (command 9's rocket), the chalet interior and exit, the cave
  jump. The helicopter was not caught in a still; its part is checked by trace only.
- Runs: holding fire, easy completes; hard fails in the gate hold (the bot does not shoot the gate control).
  Idle on easy also fails there. Six checkpoints, alps2, paris, underwater exit 0.

### Alpine Escape: music and the script's streams

- **Music.** The mission had none. The script queues `nointro` (looping) from `MIS3.MUS` as the garage blows up
  (`EStreamEvent("music", "nointro", -1, 1, 0, 0)`, 50 s into a traced run); it now plays on the music channel
  at the music volume setting. `ESetAudioMix` / `ERevertAudioMix("0:Fade Music")` around the garage scene are
  not handled; nothing is playing then.
- **Speech and cutscene audio were mostly missing too.** Only ten hand-picked clips were ever loaded, so the
  script's other streams (`garagedeux`, `roadcrash`, most of Zoe's lines) were dropped without a word, and the
  earlier note here that they played was wrong. Any stream the script names is now read from the speech
  archive on first use.
- **Prebuffer and release.** An `EStreamEvent` whose last word is set only cues the stream; `EReleaseStream`
  starts it. `garagedeux` now starts 1 s in, `roadcrash` just before the sled is put on its spline (traced).
- Not heard: headless runs open no audio device, so this is checked by trace of the events and by the names
  being present in the archives, not by ear.

### Generic script host, first step: decoded AI records and a shared scene class

Goal: another driving mission should run on the script without a hand-built host. Two pieces are out of
`AlpineEscape` and mission-neutral.

- **`src/driving/ai_records.*`** decodes a track's `AIEl`, `AICo` and `AISp` records once: elements (kind,
  flags, health, model, helicopter flag, crew, default command), commands (target, navigate / attack / target
  modes, route, spline, speeds, rate of fire, rocket count, teleport, gun flags, accuracy, damage) and spline
  names. `nfdump <gamedir> drive-ai <level>` prints them. It reads the other missions too: alps2 has 33
  elements, 37 commands, 7 splines; paris 25 / 61 / 19; underwater 45 / 68 / 38.
- **`src/driving/script_scene.*`** (`ScriptScene`) owns what is the same in every mission: vehicles the
  script moves along splines (chosen from the records: any vehicle element whose default command is navigate
  5), path stepping and the path events, the player's own vehicle on a spline (`EControlToSpline` /
  `EEndControlToSpline`, with the teleport of an `EAICommand` addressed to the player kept for the mission),
  the camera spline queue with latencies, helicopter orders and rockets, and the audio streams with prebuffer
  and release. The mission hands it each script event and a tick, and decides what an explosion does.
- **Gone from Alpine Escape:** the typed-in table of 14 sled commands, the 19 helicopter orders, the list of
  which element rides which spline, and each sled's default command number. All now come from the records.
- **Checked:** easy and hard hold-fire runs end at the same place with the same rounds left as before the
  change; three road-collision stills look the same (not byte-identical); six checkpoints, alps2, paris and
  underwater exit 0.
- **Still mission-specific in `AlpineEscape`:** the enemy sleds' lane / role table and their route driving;
  soldiers on foot; the garage, gate, tokens and trail follower; the rocket at the bridge (command 9).
- Next: lift sleds and soldiers into shared classes, then stand up alps2 on `ScriptRuntime` + `ScriptScene`.

### All four scripted rides run on the script's events

- With the script running, the road collision, the bridge, the chalet and the cave jump all start at
  `EControlToSpline`, move the sled on the path's own keys at the script's throttle, and end at
  `EEndControlToSpline`; the port's own starts by trail position and its frame-counted endings are used only
  without the script (checkpoint starts). Camera splines started during a ride are shown from the scene's
  queue until `EEndCameraAnim`.
- Traced on easy, seconds from each ride's start: road collision released at 9.7; bridge 12.9, its camera
  ending in the same tick; chalet interior 5.4, then `path_SnowMobileChalet` for 2.6 and the outside view for
  a further 6.4; cave jump 4.2 to `EPlayerWin`. The chalet figures match what the research pass inferred from
  the script (about 5.5 and 2.6).
- What changed on screen: inside the chalet the sled now slows to throttle 0.4 for a stretch as the script
  asks; after the window the sled is released 2.6 s in and halted, then set going by the script's stage-11
  timer, instead of the port's 2-second run-out; the second exit camera cuts in at 400 ticks; the sled sits
  0.70 below the path everywhere (the port had 0.48 in the chalet and 0 on the cave jump).
- After a ride the sled rejoins the trail follower at the nearest trail point ahead. In the ravine and after
  the chalet the pace now follows the script's `EAutoDriveSpeedChange` factor times the road's recorded speed,
  as on the earlier open stretches, instead of a fixed 23.
- The bridge's rocket and blast are still timed from the start of the ride by the port's frame numbers, and
  the chalet pursuer still follows its path at full rate from the window.
- Seen in stills: the helicopter over the bridge, the bar couple from the sled inside the chalet, both exit
  cameras on the chalet, the cave jump from above with the helicopter. Runs holding fire: easy and medium
  complete, hard fails in the gate hold as before; the six checkpoint starts, alps2, paris and underwater run.

### Enemies Vanquished (alps2): the mission script now runs, for the AI cast, traffic and speech

- **What runs.** On a fresh start in the Vanquish, `Mission` owns a `ScriptRuntime` and a `ScriptScene`
  (`src/driving/mission_script.cpp`). The player's car and every live AI car are offered to the triggers each
  tick and the rules, stages and timers run. Handled events: `EActivateAIElement` (the car appears and takes
  the role of its default command), `EAICommand` (role of the new command), `EDeactivateAIElement` /
  `EKillAIElement` (the car leaves), `EChangeMaxTraffic`, and the speech / cutscene `EStreamEvent`s with
  prebuffer and release. Speech lines not loaded up front are read from the archive on first use.
- **Role from a command** (the port's `AiDriver` still does the driving): attack modes 13 to 15, or "go to
  the target" with the player as target, chase; a spline is scripted flight; a route driven without an attack
  runs away; anything else holds its place.
- **Against the old hand tables.** The 35 hand-made actor cues agree with the script's lists under that rule
  in all but two rows (the hand table also hid sled 12 at list 236, and treated list 306 as removing police
  car 0 where the script gives it a hold command). The script has over 50 further cast changes the tables
  never had: police and henchman cars placed and ordered at later triggers, the ice-lake sleds' commands, the
  airstrip wave, the cargo plane. Those now happen.
- **Checked only by a tour, not by play.** A temporary harness moved the car through the 293 player triggers
  in nearest-neighbour order: 29 activations, 21 commands, 4 kills, 4 traffic changes and 10 streams fired in
  an order that reads as the mission (start, village, market, bridge jump, ice lake, airstrip), with no fault.
  Nobody has driven it. The start screen looks as before.
- **Still the port's own staging, alongside the script:** the bridge jump, the extraction and airstrip
  finale, objectives and messages, the smoke gadget hand-out, the music, the helicopters' routes and the
  cargo plane's flight. The stream lines that staging plays itself are dropped from the script's so nothing
  plays twice. Not handled yet: `EPlayerLose` / `EPlayerWin`, `EResetPlayerCarPos`, `EForceCarStop`,
  cameras, power-ups, `ESetSpecialWeapon`, `EGadgetOn`, `EAIElementSetVehicleParams`, `ESetJumpGravity`,
  soldiers on foot (elements 3, 4, 21, 25, 26).
- Checkpoint starts do not run the script and keep the hand tables.
- `ScriptScene` reads the stream kind without regard to case (`NIS` in Alpine Escape, `nis` here).

### Enemies Vanquished (alps2): countdown, failing and the police from the script

- **Two more rule types in `ScriptRuntime`.** `SRuleRange` (0x20a5f0): whole units between the target and
  the player's vehicle, below the threshold (mode 0) or above it; a level test. `SRuleSpeed` (0x20a788): fires
  on the tick the target's whole speed (length of its velocity, 0x209758) passes the threshold downwards
  (mode 0) or upwards. The host answers `target_position` and `target_speed`. Alpine Escape's host gives no
  answer, so nothing changes there. `SRuleDamage` (used here for "shot a police car" lines) is still not
  implemented.
- **Countdown.** The HUD clock is the script's timer 0: 301, 271 or 241 seconds by difficulty, started at the
  first trigger. Before this it was a fixed 300. The one-minute warning and the failure line are the
  script's own streams.
- **Failing.** `EPlayerLose` ends the mission. The script's rules for it: the countdown running out (then 4
  seconds more); the car's health gone; driving off the mountain (a trigger); and the police. Slowing below
  10 units a second within 15 units of police car 0, 5, 6 or 30 starts that car's five-second timer; getting
  back above 10, or (checked when the car next slows) being out of range, stops it; at one second left the
  mission is lost. A headless run with no input shows it: the car rolls down to police car 0, stops beside it
  and fails 25 seconds in. The banner wording ("stopped by the police", "time expired") is the port's.
- **Smoke.** `SRuleProperty("SMOK" == "ED")` on a police car is true once the player's smoke has blinded it;
  the script then gives that car command 35 (drive to a point and hold). The port's own reaction and bonus
  token still run as well.
- **Range orders.** Henchman cars 28 and 29 get their chase command when the player comes within 30 units.
- Rules for stages 1, 2, 3, 5 and 13 are never reached (no event enters those stages); the live arrest logic is
  the any-stage rules with stage 18.
- **Still not on the script:** the bridge jump and the whole extraction and airstrip sequence
  (`EForceCarStop`, `EResetPlayerCarPos`, the camera events, the second countdown, `EPlayerWin`). The port's
  own staging of those runs beside the script and the two are close in content but not in timing: the
  script's version is stage 11 on timers 5 and 2 (12 s and 18 s), counting six deaths with counter 47. Not
  played; checked by the idle run above, the five checkpoint starts and the other levels.

### Enemies Vanquished: tunnel roof and street lights

- **Tunnel roof.** The grey shape across the tunnel ceiling was the snow underlay (ground built from
  collision triangles to fill seams in the snow) seen from underneath: over a tunnel the hill's collision
  surface is lower than the drawn arch. The underlay now drops any fragment whose upward side faces away from
  the eye. The roof articles themselves were complete. Seen fixed in a still inside the first tunnel; the
  open road and Alpine Escape's forest look as before. The second tunnel was not looked at.
- **Street lights.** An article made of several pieces (post, arm, broken stump) is placed by naming one piece
  of its first bind table, and only that piece was drawn, which left lamp heads with no posts. For the snow
  village (`PLSV*`) and highway light (`POHL*`) families every unflagged piece of the second bind table is now
  drawn at its own transform: 41 street lights, 16 highway lights, 8 bins. Seen in a still of a highway light
  by the tunnel mouth.
- The same piece layout exists elsewhere and is still drawn one piece at a time: chairs, hydrants, umbrellas
  and traffic lights in Paris; hangar lights, fish and sharks underwater; guard towers, flood lights and
  freighters on the island. Not changed because none of it was looked at.

### Enemies Vanquished: police are off limits, lock-on needs a target in view, pursuers keep to the road

- **Police.** A car whose attribute file says `IS_POLICE` is never offered as a missile target. The damage
  dealt to one adds up, and past 499 points of its record's health (750, or 1250 for car 30) programmer event
  2 is raised, which the script answers with M's line and `EPlayerLose` (`PBondCar` 0x187608, read). Here the
  tally is the health the car has lost, whoever took it. On a checkpoint start, with no script, the port ends
  the mission itself.
- **`SRuleDamage`** (0x209ff0) is evaluated: more than the threshold of health lost since the last look. The
  script uses it for M's warning the first time police car 0 or 30 takes more than 19 points at once. The
  host now reports an element's health on its record's scale.
- **Lock-on.** A missile lock is only taken on a target inside the camera's view (with a little slack to keep
  a lock already held); before, anything within 185 units could be locked, on screen or not. What the
  original requires was not read; this rule is the port's.
- **Pursuing cars.** A wheeled pursuer used to drive in a straight line at the player from wherever it was.
  It now steers along the mission's road walk towards the player's place on it and turns straight at him only
  within 30 units with a clear line. One that has got ahead holds 0.6 of the player's speed, as the
  original's pursue mode does on a route; the catch-up speeds are the port's. Traced with police car 0 forced
  to pursue while the player was moved ahead along the road: it advanced node by node for 30 seconds at 15 to
  39 units a second without stopping. Sleds still chase directly (the lake is open ground), and so does
  everything in the other missions.
- Not played. The lock rule and the police tally were not exercised in a run.

### Enemies Vanquished: the bridge jump runs on the script

- **How the script stages it** (read from its lists; one step inferred). Trigger 294 on the ramp runs
  `EPlayCameraAnim` and `EResetPlayerCarPos(trigger 295, 18)`. Trigger 295 is at the ramp; 18 units above it
  hangs sphere trigger 267, which no car could otherwise reach. Its list swaps the police cars, turns the
  letterbox on, plays `path_CameraBridgeJump`, puts the car on `path_STDVanquishBridgeJump`, sets the sim rate
  to 0.6 and releases the `bridgejump` stream. Trigger 268 on the far side turns it all off with
  `EControlToPlayer`. Inferred: the float of `EResetPlayerCarPos` is a height above the trigger, which is the
  only reading that lets trigger 267 fire.
- **In the port.** `EResetPlayerCarPos` offers the place it would put the car to the triggers at once, and if
  that starts a ride the car is left where it is. While the script has the car on a spline the car is the
  path's key pose and the view is the script's camera spline; `ESetSimRate` slows the scene's paths and
  cameras (not the rest of the world). `ScriptScene` now treats `EControlToPlayer` as the end of a ride. The
  port's own bridge staging is used only on checkpoint starts.
- **Traced** by driving at the ramp: reset and `EControlToSpline` on the same tick, 240 ticks (4.0 s) on the
  path at rate 0.6, handed back at (1150, -161, 97), and the car drives on. The hand version took 5 s. Two
  stills show the letterboxed bridge with the police cars across it, a third the car on the far side.
  Patches of bare background show in the sky in those stills; that was there before.
- **Not converted:** the drop to the ice lake and the finale there (`EForceCarStop`, the resets and cameras of
  stage 11, the second countdown, `EPlayerWin`). The port's staging still runs them, and script resets are
  ignored once it has begun. The letterbox events themselves are not handled; the bars come with any scene
  camera.

### Enemies Vanquished: the extraction and the finale on the lake run on the script

- With the script running, the port's own extraction staging is off and the script's stage 11 runs it.
  Handled now: `EForceCarStop` / `EEndCarStop` (the car is held on the handbrake), `EPlayCameraAnim` (a cut
  to one of the track's `Cams` records), `EPlayCameraSpline` outside a ride (shown from the scene's queue),
  `EEndCameraAnim`, `EResetPlayerCarPos` at any time, `EObjectiveDisplayText` 8721 ("Dispatch all enemies",
  the port's wording, with the count of the six left), `ESetSubtitle` 8006, the music fade, and
  `EPlayerWin`. The cargo plane is element 17 on `path_STDPlane`, moved by `ScriptScene`. All of the
  script's speech and cutscene streams now play from the script.
- **Traced** by putting the car on the extraction trigger and, 16 seconds later, destroying the six of the
  last wave: car stopped 0.2 s in; at 4 s the wave appears, the view cuts to the fixed camera and the car is
  set down on the lake; camera ends at 7 s; car released at 9 s; objective and Q's line at 11 s; on the sixth
  death an 18 s timer starts: cutscene audio cued at 1 s, at 3 s the helicopters leave, the plane appears,
  the car is stopped and moved and the plane camera plays, music fades at 6 s, subtitle at 14 s,
  `EPlayerWin` at 17 s, banner MISSION COMPLETE. Stills show the fixed camera with the helicopters coming in,
  the lake with "Enemies remaining: 6" and a lock bracket, and the cargo plane in the plane camera.
- The second `ECallStage(9)` when the car is released does not restart the countdown: those rules fire once,
  and already had at the start.
- Seen in the trace, not looked into: the car left alone on the lake was carried about 80 units in five
  seconds, apparently pushed by the sleds.
- The whole mission now runs on its script from a fresh start except the helicopters' routes, the music, the
  smoke gadget hand-out and the first objective texts. Checkpoint starts still use the port's staging
  throughout.

