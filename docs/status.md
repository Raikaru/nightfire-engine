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
- **Timed event 3.** With a non-zero argument the event stores `arg - 1` in the pause field. Read from
  the data as a timed wait; not confirmed in `Script_Run`.

## Not done

- **Generic script hold (audit item 6).** Event 3 pauses a script (`SCRIPTINFO+156`). `SP_UnPause`
  (`0x1dca58`) resumes it from: the script player's channel when flag bit 1 is set; Action when flag
  bit 4 is set (`SP_Activate` `0x1dc338`); or accumulated hit damage reaching the threshold at
  `SCRIPTPLAYER+20` (`SP_Update` `0x1dbda8`). Census: 155 hold events in 90 scripts on every map, 46 on
  Equinox; most sit at frame 0 or 1 ("load, then wait to be started"). Doing this properly means porting
  `SP_Update` / `SP_LoadScript` and deleting about twenty special cases (per-level `auto_play`,
  `preload`, staging code in `start_ready_scripts`, the resume logic for lifts, consoles, copter and
  missile bays). It touches every scripted set piece at once.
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
