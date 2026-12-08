# Bugtracker

## General
- [x] Enemy and hostage chatter is inconsistent between missions or even areas of the same mission (i.e. works early in The Exchange but doesn't work at all for Yakuza in missions like Double Cross, Phoenix Fire etc)
  - Fixed (2026-12-08, confirmed in play on Double Cross and Phoenix Fire): the port only let NPCs speak on The Exchange's four maps. The original has no such limit; who speaks is decided by character class, and the level only picks the voice set. Speech now follows the original's talk routines. See `docs/status.md`, "NPC chatter".
- [x] Some guns (i.e. the sniper rifle) still look untextured
  - Fixed (2026-12-08, confirmed in play): the covert sniper rifle is textured, but its whole body was drawn as a reflection-mapped surface because of a flag on the model's root box. The original applies that flag per drawn box; the port now does too.
- [x] If you lose window focus or you go between a keyboard/loading screen and FPS mission, you have to click your mouse once for the window to recapture focus and this fires the weapon, costing you stealth.
  - Fixed (2026-12-08, confirmed in play): a mouse button that is down when the mouse is captured or the window regains focus is ignored until released, and an on-foot mission captures the mouse itself when it starts or its pause menu closes. See `docs/status.md`.
- [x] Loading screen: text shadow is the same color as the text
  - Fixed (2026-12-08, confirmed in play): the objective and hint lines carry inline colour markers, and the shadow copy followed them too, so it took the text's colours. Shadow, outline and highlight copies now keep their own colour.
- [x] Bond's left hand in First Person seems to not be implemented (for reload anims, the watch gadget, etc)
  - Fixed (uncommitted at the time of writing): the left arm was animated correctly but the renderer deliberately hid every arm except the one holding the weapon. Verified with screenshots of the PP7 reload and the watch, then confirmed in play (2026-12-03).
- [x] Alt fire anims not complete (i.e. the Wolfram PP7 silencer screw-on animation)
  - Fixed (2026-12-08, confirmed in play, with the silencer visible and guards hearing by each sound's own range): changing fire mode now plays the mode's own switch animation (the silencer going on or off, with its sounds), and the silenced PP7 and P2K now sound silenced to the player. The guards already heard a different, quieter effect. See `docs/status.md`, "Fire mode switch".
- [x] Quitting a mission should return you to the missions menu, not to the start screen.
  - Fixed (2026-12-08, confirmed in play): Quit on the pause menu or the mission-failed page, on foot and driving, now opens the mission list.
- [x] Reload sounds for some guns (i.e. the shotgun) not playing
  - Fixed (2026-12-08, confirmed in play): a player's own weapon handling sounds (reload, clip, shell, chamber) are 3D effects, and with no position given they were played at the map's origin, so they faded with distance from it; the shell sound is low priority and was dropped first. They now play at the player. See `docs/status.md`.

- [x] Enemies appear above the ground and drop, most visibly after the second hallway cutscene on Double Cross's first section
  - Fixed (2026-12-08, confirmed in play): an NPC's authored position is its body centre, about 1.1 above the floor; the port took it for the feet and added the body height again. They now appear within 5 cm of where they rest. See `docs/status.md`.

- [x] Rain and wind sound the same indoors as outdoors, and rooms have no reverb
  - Fixed (2026-12-08, confirmed in play): the app never told the audio which room the listener is in. It now passes the room's reverb amount and enclosed flag, as the original does; enclosed halves outdoor-flagged effects (rain, wind) and the room's reverb comes on.
- [x] Bullet marks float off the surface
  - Fixed (2026-12-08, confirmed in play): they were placed 5 cm off the wall; now on it, with a depth offset when drawn.

## The Exchange
- [x] Lighting of the truck at the beginning of the mission still looks wrong
  - Closed (2026-12-08) as how the model is: the wood, grille and stripes are textured and the painted panels use plain colour-ramp textures. One known difference left alone: lights are picked with a fixed 3 m radius where the original uses the object's own size. See `docs/status.md`.
- [x] There's a bypass on the side of the first bridge where a cutscene plays and Bond wall-hugs his way across. Controls are broken for that interaction
- [x] Same with the wall hug interaction along the castle side wall
  - Fixed (2026-12-08, confirmed in play at both ledges): each ledge has an invisible blocker that its own switch channel turns off while Bond hugs the wall. Bond's write to that channel never reached the mission, so the blocker stayed solid and pushed him back at the window end. The write now goes through (same for wires). See `docs/status.md`, "Ledge blocker".
- [x] The tightrope in that section doesn't play the suspense music 
  - Fixed (2026-12-08, confirmed in play): the original sends the sneaking music event on every update Bond is on a wire or shuffling along a ledge; the port never sent it. Now it does, for both.

## Double Cross
- [x] For cutscenes, enemies do not have any guns in their hands
  - A fix landed in commit `b356796` (NPCs hold their guns during scripted scenes). Confirmed in play on Double Cross (2026-12-08).
- [x] Glass break behavior is inconsistent. Some of it just doesn't break (but you can walk through it) and sometimes it just vanishes
  - Fixed: commits `ac61a0b`, `c2c7e98`. Glass and props are solid until broken, break on a hit to their own shape, and leave shards or debris. Played.
- [x] Some of the models are turned 90 degrees in the second part of the mission (garden area). Notably a bridge that crosses a water way.
  - Fixed: commit `068f0ca`. Placements were rotated from the wrong field of the level data. Confirmed in play on Night Shift and The Exchange; the garden bridge was only checked with screenshots and the guards' path data, not replayed.
- [x] A sniper and some enemies in the garden area begin to shoot at you before you ever are visible to them (i.e. while you're still in the bathhouse)
  - Still happens after the rotation fix `068f0ca` (retested 2026-12-03), so the rotated AI visibility volumes were not the cause.
  - No longer happens (2026-12-08): three replays could not reproduce it, and neither could headless runs from the bathhouse entrance. Which earlier change fixed it is not known. The app now prints each guard's first sighting with both positions to the terminal, for use if it comes back.
- [x] Map geometry: hole in the floor near the kitchen (collision still fine, player doesn't fall through)
  - Still present after the rotation fix `068f0ca` (retested 2026-12-03), so it is not a rotated floor piece.
  - Fixed (2026-12-08, confirmed in play): it was not missing geometry. A floor shadow sheet for the corridor between the dining room and kitchen was drawn before its room, over the sky, and then stopped the floor being drawn under it. Rooms are now drawn before the pieces inside them.

## Phoenix Fire
- [x] The ronin turrets aim perfectly at you even when you're behind a wall, and the moment you expose yourself they begin to fire. in the real game there is a spin up period for them.
  - Changed (2026-12-08, confirmed in play: aim, walls and shooting one dead): the original's turret code has no spin-up, but its aim eases onto the target and it fires along the barrel as it points, so the first rounds miss. The port now does the same instead of holding fire and then hitting exactly. See `docs/status.md`, "Ronin turrets".


