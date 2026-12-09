# DRIVING.ELF effects: explosions, bullet tracers, muzzle flash (snowmobile mission, MIS3)

All addresses are in the shipped `DRIVING.ELF`. "Read" = taken directly from disassembly or file bytes.
"Inferred" = my interpretation. Scratch files are in `scratch/`.

Summary of the three answers:

| Effect | What the game draws | Assets |
|---|---|---|
| Explosion | A named "Giotto" effect from the GFX gallery: 8-10 particle emitters of textured, rotating, colour-keyed billboards (fire sprites, smoke puffs, sparks), plus debris chunks | `MISC.VIV data\gfx\data\sav_gall1.gal` (definitions), `MIS3.VIV data\render\sav_partic01.ssh` (256x256 atlas `MAIN`) |
| Tracer | One camera-facing textured quad, 2.5 m long, 0.028 m wide, additive, flying from muzzle to hit point at 130 m/s; every 3rd shot only | `MIS3.VIV data\render\common.ssh` image `otrc` (32x16), values from `data\tuning\Render\FX\snow1a_mis3.tun` |
| Muzzle flash | One additive textured quad at the muzzle, random one of 3 starburst textures and one of 4 rotations per frame, 4 ticks long, shrinking x0.75 per tick | `common.ssh` images `flb1`, `flb2`, `fla5` (64x64) |

The port's texture loader already decodes all of these (`nfdump <gamedir> ssh MIS3 render/sav_partic01.ssh <dir>`
and `... render/common.ssh <dir>` wrote correct BMPs; the particle atlas cells are cut by the existing
`crop_sprite()`). The `.gal` file has no parser in the port yet; a working Python one is `gal.py` (below).

---------------------------------------------------------------------------------------------------

## 1. Explosions

### 1.1 The event chain (read)

- `ESpawnExplosionStatic` (id 154), ctor `0x15afe0`, dtor `0x15b010`. Record fields: `+4` trigger ref, `+8`
  second ref (object with a position at +48, used when the trigger is null), `+12` int, `+16` int, `+20` float,
  `+24` int, `+28` ref. The dtor takes the trigger's position (first 12 bytes of the trigger) and builds an
  `ESpawnExplosion` (ctor `0x159fb8`) with: position, "normal" `(0,0,1,1)`, no scene object, owner index -1,
  and its own fields copied through.
- `ESpawnExplosion` (id 33), event-list factory `0x15ae90`, dtor `0x15a098`. Object fields:
  `+4` position, `+20` normal, `+36` scene object, `+44` owner index, `+48` owner, `+52` int A, `+56` int B,
  `+60` float **yield**, `+64` int **kind**, `+68` **Effect record** (`ef`) or null, `+72` float, `+76` name pointer.
  For the event-list form `(0, 2, 2, 20.0, 0, <ref>, 1.0, 0)` the words map to
  `+48, +52, +56, +60 (yield), +64 (kind), +68 (ef ref), +72, +76`.
  For the static form `(trigger, 0, 2, 2, 20, 9|0, 0)` they map to `trigger, -, +52, +56, +60 (yield), +64 (kind), +76`.

So in both forms: `2, 2` = A and B (passed on to `Simulation::SpawnExplosionObject` `0x200200`, the damage
object), `20.0` = yield (damage radius/strength, also the light and camera-shake strength), and the
`9 or 0` of the static form / the `0` of the list form is the **kind** that picks the visual.

### 1.2 Which visual is picked (read, dtor `0x15a098`..`0x15a7d4`)

1. If `+68` (an `ef` record) is set: use the gallery effect that `ef` names (its word +24, see 1.3).
2. Else if `+76` (name pointer) is set: that name.
3. Else if B (`+56`) == 30: `"FODHitEffect"`.
4. Else if kind == 9: **`"snowspecificexplosion"`**. kind == 6: `"rocketsplash"`.
5. Else if the player's vehicle reports "under water" (vcall, field +188): `Un_ExplL` (yield > 600),
   `Un_ExplM` (> 200), else `Un_ExplS`.
6. Else if kind is 2..5, 10, 80 or 96: `Ex_SmallD`, `Ex_SmallD2`, `Ex_SmallD3` chosen by `tick % 3` (table `0x32bbd0`).
7. Else: if the owner (`+48`) is the player object: `Ex_SmB00/01/02` (table `0x32bbe0`), otherwise
   **`Ex_Small`, `Ex_Small2`, `Ex_Small3`** (table `0x32bbf0`), cycling with a global counter at `0x32bbdc`
   (0,1,2,0,...; one step per explosion that reaches this branch).

The name is looked up in the gallery (`0x232f48`) and the effect started at the position (`0x2330b0`).
The dtor then also: creates the damage object (`0x200200`), adds a dynamic light
(`RHighLevelLightManager::AddExplosion(pos, yield)` `0x1afa88`), shakes the camera (`0x1eb078`), and plays sounds.
Those were not read further. I found no other drawing in this path: the picture is the gallery effect.

**For the snowmobile mission script (group 421 of the track, 38 `ESpawnExplosionStatic`):**
- 24 are `(trigger, 0, 2, 2, 20, 9, 0)` -> `snowspecificexplosion`.
- 6 are `(trigger, 0, 2, 2, 20, 0, 0)` -> `Ex_Small` / `Ex_Small2` / `Ex_Small3` in rotation.
- 8 are `(0, 0, 2, 2, 20, 0, 0)` (null trigger; position from the second ref / nothing).

**Props' own event lists (event 33, the 6th word is an `sr` reference to an `ef` record of the same article):**

| Article | `ef` target | Gallery effect (`ef` word +24 -> `sr` string `GIOT::<name>`) | yield |
|---|---|---|---|
| `explodingbarrel` | ef#1[0] | `snowspecificexplosion` | 100 |
| `NOED_s1shack02` (hill shack) | ef#1[0], [64], [128] | `Ex_Small3`, `Ex_Small3`, `Ex_Large` (empty in this gallery: draws nothing) | 20 |
| `LookOutTowerExplosion` | ef#2 | `snowbridgeexplosion` | 20 |
| `BigBridgeExplosion` | ef#1, ef#3, ef#2 | `snowbridgeexplosion` x3 (ef#4 = `snowfire`, not fired by event 33) | 20 |
| `NOBG_Garage_Explode` | ef#1[64], then ef#1[0] | `snowbridgeexplosion`, then `snowptanksideexp` | 1000 |

(`GIOT::snowlandingdeep`, named by 4 `ef` records of the tower, does not exist in `sav_gall1.gal`.)

### 1.3 `ef` record = `CARP::Effect`, 64 bytes (read from data + its use in `0x15a098`, `0x1479c0`)

`+0` position (x,y,z,1) in article space; `+16` flags; `+20` u32 whose byte 1 (`+21`) is the node/part index
the effect is attached to and byte 3 an id; `+24` `sr` reference -> string `GIOT::<gallery effect name>`
(resolved at load to the gallery effect); `+32` orientation quaternion (x,y,z,w). An `ef` payload holds
`count` records followed by one all-zero record.

### 1.4 `EPlaySystemAnim` and `ps`: **not a particle system** (read)

`EPlaySystemAnim` dtor `0x154ad8`. Fields `+4` type, `+8` (8 or 4), `+12` instance ref, `+16` fourth ref.
If both refs are set it takes `sceneObj = *(arg4 + 8)` and calls `0x1a27a0(sceneObj->+40, type, +8, global, 2)`,
the scene-object animation player. Nothing else. In the mission script the fourth argument resolves to
`<<Map>>::{ps 0000}::<byte offset>`: an entry of the track's single `ps` table (group 421, 348 records of 32
bytes, one per placed scriptable instance). Word +8 of a `ps` record is filled at run time with the instance's
scene object. So the fourth argument only tells the event *which placed object* to animate; it draws no
effect. (In the per-article lists the same argument is a dangling `sr` index, e.g. sr#7 of
`NOBG_Garage_Explode` does not exist; there the scene object comes from the firing context.)
The fire and smoke seen when a prop breaks up come only from the event 33 records in the same list.

### 1.5 The gallery file `sav_gall1.gal` (format worked out from the bytes; parser `gal.py` reproduces the whole file)

Which gallery: the ELF has `sav_gall1.gal` / `ears_gall1.gal` / `gall1.gal` next to `sav_partic01.ssh` /
`ears_partic01.ssh` / `partic01.ssh` (`0x3ac720`..). MIS3.VIV ships `sav_partic01.ssh`, so the pairing is
`sav_gall1.gal` (inferred from the names; every sprite name and UV in `sav_gall1.gal` matches a cell of
`sav_partic01.ssh`, which confirms it).

Layout (little-endian, 16-byte records `{u32 tag, u32 info, u32 n, u32 offset}`, tags byte-reversed):
- record 0: `GGAL`, `info >> 5` = number of effects (79).
- records 1..79: `GANM`, `info >> 5` = number of puppets `c` of that effect.
- then, per effect in order, `3c + 4` records: `c` puppet heads (tag = u16 number + `gp`/`gg`/`gd`/`gs`,
  info low byte 0x13), the four fields `Flgs`, `Name`, `NUMP`, `LIFE` (info low byte 2, `info >> 8` = size),
  then per puppet a key block (`gk0`, info low byte 3, `info >> 8` = total bytes, `n` = number of keys) and
  its `Name`.
- The data follows the record table. **The `offset` words are stale** (they assume a different base and
  16-byte alignment). The real data is laid out sequentially in record order, every item padded to 32
  bytes, starting at file offset `0x4d00`. Walking it that way consumes the file to `0x1a880` of `0x1a900`
  and every name and sprite tag lands where expected.
- Puppet kinds: `gp` particle emitter (key 244 bytes), `gg` glare (64), `gd` debris (96), `gs` sound (112).

`GFXGallery::CANVAS_Draw` `0x234818` walks the puppets each frame: `gp` -> `PARTICLE_Draw` `0x2360c0` with the
puppet's **first key only** (`GET_FirstIdleKey` `0x233f18`), `gg` -> glare, `gd` -> debris with key
interpolation (`GET_Keys` `0x233df8`), `gs` -> sound.

### 1.6 A particle key (244 bytes) (read: `PARTICLE_Draw` `0x2360c0`, `PARTICLE_Add` `0x235ed0`, `RParticleLibrary::MungeData` `0x1e80b0`, `MungeDataForPlatform` `0x1f3188`, `ResetParticle` `0x1f29d8`, `RParticleSystem::Update` `0x1e65c0`, `UpdateBlock` `0x1f3ca8`, `RenderBlock` `0x1f3dc8`)

Key header: `+0` emitter offset xyz from the effect origin, `+12` key time in frames, `+16` quaternion,
`+32` key flags. The 176-byte `GenericParticleData` starts at key `+48`; offsets below are from there (`g`).

| g | type | meaning | how it is used |
|---|---|---|---|
| 0, 8 | f32 | spawn position spread on world X and Z | pos.x += uniform(-g0, g0), pos.z likewise |
| 4, 20 | f32 | speed along the emitter axis, and its variance | v = axis * (g4 + uniform(-g20, g20)). Units: metres per frame |
| 16, 24 | f32 | sideways speed variance on the two other emitter axes | v += side * uniform(-g16,g16) + third * uniform(-g24,g24) |
| 12 | u32 | particle count | PS2 uses round(count / 2) per emission frame, see below |
| 28 | u32 | flags | 0x2 one-shot; 0x200 additive; 0x20 streak (triangle with `sprk` texture, additive); 0x10 align rotation to screen velocity; 0x8 rotating (set automatically when g84 != 0); 0x40/0x80/0x100 size or alpha taken from per-particle random byte (unused by the effects below) |
| 32 | f32 | drag | velocity *= g32 every frame |
| 36 | 4cc | sprite name (informational; byte-reversed, e.g. `ex10`) | not used for drawing, the UVs are |
| 52, 56 | f32 | size at birth, size at death | size(t) = end + t * (start - end), t = remaining life fraction; it is the quad's half-width (the code multiplies by sqrt(2) and uses it as the corner radius) |
| 60 | u32 | lifetime in frames (capped at 255) | |
| 64, 68 | u32 | emission "on" frames, "off" frames | with flag 0x2 the emitter only emits while age <= on |
| 76, 80 | f32 | gravity and variance | multiplied by 127 into a signed byte b; every frame v.y -= b / 4096. Negative = rises |
| 84 | f32 | rotation variance, in turns | initial angle = uniform(-g84, g84) * 360 degrees; drawn angle = t * initial angle (so it turns back to 0 over the life) |
| 96, 100, 104 | f32 | u0, v0, uv size in the 256x256 `MAIN` atlas | (cell x + 0.5)/256, (cell y + 0.5)/256, (cell size - 0.5)/256 |
| 112, 128, 144 | 4 x f32 each | colour at birth, at half life, at death, order **A, R, G, B**, 0..255 | linear between the keys: birth->mid over the first half of the life, mid->death over the second |
| 168 | u32 | start delay in frames (0 in all effects listed here) | |

Per frame (`UpdateBlock`): `pos += vel; vel *= drag; vel.y -= b/4096; life -= 1`.
Frames are simulation ticks (the same counter the tracers use, see 2); I assume 60 per second.

Emission (`Update` + `0x1e5cd8`): for the one-shot emitters with on = 1 the rate is `round(count/2)` particles
per frame and the emitter emits on frames 0 and 1, the first one being skipped (the "emitted" counter
starts at 1.0): total = `2 * round(count/2) - 1`, e.g. count 7 -> 7, count 17 -> 17, count 4 -> 3.
`SnowCloud` (count 50, on 10): 2.5 per frame for 11 frames, about 27. The count is further scaled by a
global "particle percent" (`0x425148`, /256) that I did not trace. At most 1024 particles exist at once.

Emitter axes (`PARTICLE_Draw`): main axis = (0,1,0), side axis = (1,0,0), both rotated by the effect's
orientation. For script explosions the orientation is built from the "normal" (0,0,1) used as the Z row of
the basis, i.e. identity (inferred), so the main axis is world up.

Blend and colour (`RParticleParticleCache` ctor `0x1f34d8` sets up three batches; `RenderBlock` fills them):
- default: texture `MAIN`, normal alpha blend. GS ALPHA = `0x80_00000044` = (Cs - Cd) * As + Cd.
- flag 0x200: texture `MAIN`, additive with alpha. ALPHA = `0x80_00000048` = Cs * As + Cd.
- flag 0x20: texture `sprk` (common.ssh), additive without alpha (ALPHA 0x68, FIX 128), drawn as a
  3-vertex streak from the particle to particle - velocity * g56.
- Colour conversion: the munge multiplies the 12 colour floats by 1/512 and the three alphas by a further
  0.5; the renderer multiplies by 255 and packs to bytes. Result on the PS2 scale (0x80 = 1.0):
  **RGB tint = file / 256** (255 = texture unchanged), **alpha = file / 512** (255 -> 63 -> about 0.5).
  The atlas texels themselves have alpha up to 0x80 (= 1.0). So as read, a particle is at most about 50 %
  opaque (or adds at most half its colour). I could not rule out a later x2 in the VU1 program; if the port's
  result looks too thin, that factor is the first thing to try.

### 1.7 Values for the snowmobile mission's explosions

Columns: count, atlas cell (x,y,size), flags, life (frames), size start -> end (m, half-width), speed +-
variance (m/frame, up), sideways variance (x,z), spawn spread (x,z), drag, gravity +- variance (file units),
rotation (turns), colours A,R,G,B birth > mid > death. `fl=202` = additive.

`snowspecificexplosion` (Flgs 9, LIFE 140): script explosions with kind 9, and the exploding barrel.

```
tallsmoke  n=7  Isk1 (64,64,64)   fl=002 life=140 size 1.78->3.56 speed 0.134+-0.085 lat(0.110,0.146) pos(0,0)         drag 0.936 grav -0.0513+-0.0244 rot 0.5   (255,80,52,33)>(118,42,42,42)>(0,10,10,10)
smoke      n=9  Isk1 (64,64,64)   fl=002 life=110 size 0.66->3.52 speed 0.037+-0.110 lat(0.122,0.134) pos(0,0)         drag 0.929 grav -0.0244+-0.0244 rot 0.5   (255,73,54,33)>(95,40,40,40)>(0,36,36,36)
fireblack  n=4  ex10 (0,0,64)     fl=002 life=70  size 0.44->3.08 speed 0.098+-0.110 lat(0.146,0.146) pos(0.05,0.05)   drag 0.936 grav -0.015          rot 0.4   (255,213,142,210)>(255,223,201,200)>(0,73,48,33)
bigfire    n=4  exp6 (64,0,64)    fl=002 life=65  size 0.66->3.08 speed 0.085+-0.085 lat(0.159,0.171) pos(0.05,0.05)   drag 0.865 grav -0.122          rot 0.22  (255,226,191,165)>(193,255,255,255)>(0,134,134,134)
fireball   n=17 ex10 (0,0,64)     fl=002 life=70  size 0.66->2.86 speed 0.037+-0.103 lat(0.115,0.115) pos(0.090,0.077) drag 0.936 grav -0.015          rot -0.41 (255,236,193,228)>(124,255,255,255)>(0,78,61,61)
spark      n=6  bla1 (160,192,32) fl=002 life=116 size 0.07->0    speed 0.134+-0.146 lat(0.244,0.220) pos(0.05,0.05)   drag 0.95  grav +0.1463+-0.0488 rot 1     (255,253,255,217)>(255,255,255,255)>(0,206,206,206)
bigfire2   n=7  exp6 (64,0,64)    fl=202 life=50  size 0.44->2.20 speed 0.085+-0.098 lat(0.183,0.183) pos(0.05,0.05)   drag 0.922 grav -0.018          rot 0.22  (255,226,191,165)>(193,255,255,255)>(0,134,134,134)
youngspark n=6  bla1 (160,192,32) fl=002 life=119 size 0.10->0    speed 0.171+-0.146 lat(0.195,0.195) pos(0.03,0.03)   drag 0.95  grav +0.1463+-0.0732 rot 0.463 (255,220,128,44)>(255,255,255,255)>(0,206,206,206)
SnowCloud  n=50 gls1 (0,224,32)   fl=002 life=40  size 0.89->0.89 speed 0.077+-0.180 lat(0.231,0.269) pos(0,0)         drag 0.95  grav +0.2308         rot 0     (255,235,233,224)>(114,255,255,255)>(0,255,255,255)   (on = 10 frames)
+ debris puppet gd1 "SnowChunks" (96-byte key, not decoded)
```

`Ex_Small` (Flgs 1, LIFE 120): script explosions with kind 0 (rotating with `Ex_Small2`, `Ex_Small3`).

```
tallsmoke  n=7 puff (192,192,64) fl=002 life=120 size 0.88->3.30 speed 0.134+-0.085 lat(0.110,0.146) drag 0.936 grav -0.01+-0.0244   rot 0.5   (255,80,52,33)>(146,42,42,42)>(0,10,10,10)
smoke      n=9 puff (192,192,64) fl=002 life=110 size 0.66->3.52 speed 0.037+-0.110 lat(0.122,0.134) drag 0.929 grav -0.0244+-0.0244 rot 0.5   (255,73,54,33)>(149,40,40,40)>(0,36,36,36)
fireblack  n=4 exp2 (128,0,64)   fl=002 life=70  size 0.44->3.08 speed 0.098+-0.110 lat(0.146,0.146) drag 0.936 grav -0.015          rot 0.4   (255,213,142,210)>(255,223,201,200)>(0,73,48,33)
bigfire    n=4 exp6 (64,0,64)    fl=002 life=65  size 0.66->3.08 speed 0.085+-0.085 lat(0.159,0.171) drag 0.865 grav -0.122          rot 0.22  (255,226,191,165)>(193,255,255,255)>(0,134,134,134)
fireball   n=5 exp2 (128,0,64)   fl=002 life=70  size 0.66->2.86 speed 0.037+-0.098 lat(0.134,0.146) drag 0.936 grav -0.015          rot 0.5   (255,236,193,228)>(193,255,255,255)>(0,78,61,61)
spark      n=6 bla1 (160,192,32) fl=002 life=116 size 0.12->0    speed 0.134+-0.146 lat(0.244,0.220) drag 0.95  grav +0.1463+-0.0488 rot 1     (255,253,255,217)>(255,255,255,255)>(0,206,206,206)
bigfire2   n=4 exp6 (64,0,64)    fl=202 life=50  size 0.44->2.20 speed 0.085+-0.098 lat(0.183,0.183) drag 0.922 grav -0.018          rot 0.22  (255,226,191,165)>(193,255,255,255)>(0,134,134,134)
youngspark n=6 bla1 (160,192,32) fl=002 life=119 size 0.15->0    speed 0.171+-0.146 lat(0.195,0.195) drag 0.95  grav +0.1463+-0.0732 rot 0.463 (255,220,128,44)>(255,255,255,255)>(0,206,206,206)
streak     n=9 dbsm (192,128,64) fl=212 life=44  size 0.66->2.42 speed 0.146+-0.098 lat(0.232,0.232) drag 0.872 grav -0.0244         rot 0.463 (255,213,118,55)>(47,231,83,12)>(0,255,255,255)   (on = 2; additive, velocity-aligned)
```

Every other effect (`Ex_Small2`, `Ex_Small3`, `snowbridgeexplosion` with sizes 4-13 m and LIFE 300,
`snowptanksideexp`, `snowfire`, `snowbullethit`, `snowenemyvehiclehit`, ...) is dumped in the same form in
`scratch/fx/sav_gall1_effects.txt` (all 79 effects, glare/debris/sound keys as raw words).

Reading the numbers: an explosion is 60-90 sprites. The fire is 20-30 quads of the painted fireball
cells (`ex10`, `exp6`, `exp2`, each 64x64 with its own alpha), starting 0.9-1.3 m wide and swelling to
4-6 m in about 1.1 s while fading; the smoke is 16 dark-tinted `Isk1`/`puff` quads growing to 7 m over
about 2 s; sparks are small `bla1` dots that arc and fall. That is why the port's untextured soft discs
read as "yellow mist": the shape of a fireball is in the atlas cells, and the port draws none of them.

### 1.8 What the port needs for explosions

1. Load `MISC.VIV data\gfx\data\sav_gall1.gal` with the walk in 1.5 (reference: `gal.py`) and
   `MIS3.VIV data\render\sav_partic01.ssh` image `MAIN` (already decoded by `ssh_texture`; one texture, the
   keys carry atlas UVs).
2. On `ESpawnExplosionStatic` / `ESpawnExplosion` pick the effect name by 1.2 (kind 9 ->
   `snowspecificexplosion`; kind 0 -> `Ex_Small`, `Ex_Small2`, `Ex_Small3` in turn; a non-null `ef`
   reference -> the name in that `ef` record's `sr` string, at the `ef` position transformed by its part).
3. For each `gp` puppet emit and simulate per 1.6, and draw camera-facing rotated quads from the atlas
   cell, alpha-blended, or additive when flag 0x200 is set; tint and alpha from the three colour keys.
4. Not needed for a first match: `gd` debris chunks, `gg` glares, the dynamic light, camera shake.

---------------------------------------------------------------------------------------------------

## 2. Bullet tracers

### 2.1 Code (read)

- `RayShell::StaticStoreTracer(start, end, type, sceneObj, index)` `0x19a9b8`: appends
  `{start xyz, birth tick, end xyz, type}` (32 bytes) to `RayShell::fTracer` (`0x3320c0`, max 64, count at
  `0x3320b4`). Called through `RayShell::StoreTracer` `0x19a988` from the three places a ray resolves
  (`0x19a260` world hit, `0x19a484` Fire, `0x19a81c` object hit), with the ray origin and the hit point.
  Type 0 (henchmen) tracers start 2 m further along.
- `RayShell::DrawTracers` `0x1993e8` (every frame, from `0x1c5b74`): drops tracers older than 60 ticks; for
  each: `age = (now - birth) * dt` (dt = float at `0x339f50`), `dir = normalize(end - start)`,
  `head = start + dir * (age * Speed + Length)`; if the head is past `end` the tracer is deleted, otherwise
  `RBulletStreak::Add(head, dir, type)` `0x1d8048`. If the tracer has a scene object (the gun) and a global
  flag is set, `start` is re-read from the gun each frame and `age` is squared first.
- `RBulletStreak::Add` `0x1d7d78`: `toCam = normalize(cameraPos - head)`, `side = normalize(cross(dir, toCam)) * Width`,
  `tail = head - dir * Length`. Six vertices (two triangles): head+side, head-side, tail-side, tail-side,
  tail+side, head+side. UVs (set once in `RBulletStreak::Init` `0x1d7620`): head edge u = 0, tail edge u = 1;
  v = 1 on the +side edge and 0 (0.1 at the tail) on the -side edge. Vertex colour = tuned colour >> 1.
  At most 12 streaks per texture per frame.
- `RBulletStreak::Draw` `0x1d7c18`: one triangle-list draw per texture, then the lists are emptied (they
  are rebuilt every frame). Material: additive, GS ALPHA `0x80_00000048` = Cs * As + Cd; texture clamped.
- Textures (`RBulletStreak::fShapeNames` `0x3349a0`): 0 `wtrc`, 1 `ytrc`, 2 `otrc`, 3 `btrc`, all 32x16 PSMT8
  in `render\common.ssh`.
- Types (`fStreakNames` `0x3349b0`): 0 Henchmen, 1 Vanquish, 2 SuperSnowmobile, 3 SUV, 4 Captain,
  5 Ultralight, 6 Sentinel. Per-type table at `0x423f38`, 24 bytes: colour, texture, width, length, speed, count.
- Which type and how often (`EFireWeapon` dtor, `0x14cf40`..`0x14d088`): the type is the firing vehicle's
  attribute `BULLET_STREAK_TYPE`; a per-vehicle shot counter runs 0..Count-1 and **only the shot taken when
  the counter is 0 stores a tracer** (the others pass type -1).

### 2.2 Values for the player's snowmobile gun

`data\sim\attrib\pvehicle\supersnow.atr`: `BULLET_STREAK_TYPE=2` (SuperSnowmobile). From
`data\tuning\Render\FX\snow1a_mis3.tun`:

| Field | Value |
|---|---|
| `BulletStreakTexture{SuperSnowmobile}` | 2 -> `otrc` (orange streak, bright rounded head at u = 0 fading to the tail) |
| `BulletStreakColour` | 255,210,140,45 (A,R,G,B inferred from the other rows: SUV 255,95,150,200 is the blue one, Captain 218,255,255,255 the white one) |
| `BulletStreakWidth` | 0.014 -> half-width, the quad is 0.028 m wide |
| `BulletStreakLength` | 2.5 m |
| `BulletStreakSpeed` | 130 m/s |
| `BulletStreakCount` | 3 -> one tracer per 3 shots |

Enemies in the same mission: Henchmen = texture 1 `ytrc`, colour 255,210,95,35, width 0.02, length 1.9,
speed 70.9, count 2.

### 2.3 What the port needs

Load `otrc` from `common.ssh` (PSMT8, already decoded). On every third shot record (muzzle, hit point,
time). Each frame draw one quad per live tracer as in 2.1: head at `muzzle + dir * (130 * age + 2.5)`, tail
2.5 m behind, half-width 0.014 m, facing the camera around its long axis, additive, tinted
(210,140,45)/255; remove it when the head passes the hit point (or after 1 s). The "diamond" in the port
is the stretched octahedron; the original is a flat textured streak whose shape comes from the texture.

---------------------------------------------------------------------------------------------------

## 3. Muzzle flash

### 3.1 Code (read)

- Trigger: event `EActorMuzzleFlash` (id 39), dtor `0x1479c0`: takes an `ef` record (the muzzle point) and
  its node matrix, transforms the point, and calls `ActWeapon::StartMuzzleFlash(pos)` `0x116720`.
- `StartMuzzleFlash`: the weapon has 8 flash slots (20 bytes at weapon +132: pos, end tick, strength).
  A free slot gets `end = now + 4 ticks` and
  `strength = 0.75 + rand[0, 0.25) + min(distance_to_player / 400, 0.5)`.
  It also sets weapon +308 = now + 7; `CurrentMuzzleFlashStrength` `0x116948` = (that - now) / 7, used for the
  muzzle light on the character, not for the sprite.
- Drawing, `ActWeapon` render `0x1169c8`: for each live slot, `scale = strength * size * 0.75^(ticks since start)`.
  - First-person weapon (weapon flag bit 1): `RMuzzleFlash::DrawPOV(weaponMatrix, pos, type, scale)` `0x1e5808`.
    Size and type by current weapon type (jump table `0x367430`): type 26 -> 0.18 / set 2; 27 -> 0.06 / set 6;
    28 -> 0.08 / set 3; 29 -> 0.10 / set 7; 30 -> 0.20 / set 7; **every other weapon type (including 0, 23,
    24, 25, so the snowmobile gun whichever of those it is) -> size 0.078, set 0**.
  - Otherwise (enemies' guns): `RMuzzleFlash::Draw` `0x1e55f0`, a 26-vertex 3D strip model textured with
    `fl3d` / `fl2d`, scale = 0.4 ("Henchmen muzzle flash size") * strength * 0.75^t * 0.25.
- `DrawPOV`: a 4-vertex strip, corners (-1,-1,0), (1,-1,0), (-1,1,0), (1,1,0) in the weapon's local XY
  plane, translated to `pos` and uniformly scaled by `scale`; vertex colour `0x687f7f7f` (RGB 1.0, alpha
  0x68 = 0.81); additive (GS ALPHA `0x80_00000048`). Each draw picks a random one of 4 UV sets (the unit
  square rotated by 0/90/180/270 degrees) and a random one of the set's 3 textures.
- Texture sets (`0x3350f0`, 8 rows of 3 names): 0 `flb1, flb2, fla5`; 1 `flPI` x3; 2 `flb1, flb4, flb5`;
  3 `flTA, flT1, flT2`; 4 and 5 `flb1, flb2, fla5`; 6 `fd01, fd02, fd03`; 7 `ult1, ult2, ult3`. All are
  64x64 PSMT8 images in `render\common.ssh`.

### 3.2 The snowmobile gun's data (read from `MIS3.VIV data\actors\weapons\ssm_mg.crp`)

The gun article has one `ef` table of 6 records and two event lists, one per barrel:
- `el#1`: `EFireWeapon(ef#1[64])` + `EActorMuzzleFlash(ef#1[64])`; `ef#1[64]` = (-0.0291, 0.0501, 0.3950)
- `el#2`: `EActorMuzzleFlash(ef#1[192])` + `EFireWeapon(ef#1[192])`; `ef#1[192]` = (+0.0303, 0.0501, 0.3950)

(positions in the gun model's space, both attached to node 0; the other four records are two points 9 cm
further forward and the two shell-casing ejection points `casing1`/`casing2`). So the gun has two barrels
6 cm apart, each shot fires one list, and the same point is the origin of the shot's ray (and so of the
tracer) and of the flash.

### 3.3 What the port needs

Load `flb1`, `flb2`, `fla5` from `common.ssh` (yellow starbursts on black; decoded already). On each shot
start a flash at the gun's muzzle point lasting 4 ticks. Each frame draw one additive quad in the gun's
local XY plane (i.e. facing back along the barrel toward the player), half-size
`0.078 * strength * 0.75^tick` metres (about 0.06-0.10 m at the first tick; strength 0.75-1.0 plus a
distance term that is 0 for the player's own gun if `pos` is local, see below), with a random texture of
the three and a random quarter-turn every frame, colour x1.0, alpha 0.81.

---------------------------------------------------------------------------------------------------

## Could not determine

- Whether particle alpha really tops out at about 0.5 (1.6). Read as such on the EE side; the VU1 program
  that draws the quads was not disassembled.
- The simulation tick rate. Lifetimes, speeds per frame and the tracer's 60-tick cut-off are all in ticks
  of the counter at `0x339f54`; 60 per second is assumed.
- The global particle-count scale (`ParticlePercent256`, `0x425148`) and whether the PS2 halving of counts
  should be kept on a PC port.
- The effect-level `Flgs` (0, 1, 8, 9) and exactly how `LIFE` ends an effect. `CANVAS_Draw` was read only for
  the puppet dispatch.
- `gd` debris keys (96 bytes: the snow chunks thrown by `snowspecificexplosion`), `gg` glare keys (64 bytes)
  and `gs` sound keys (112 bytes): located and dumped, not decoded.
- The exact orientation given to script explosions (the basis built from the (0,0,1) "normal"); world-up
  emission is inferred.
- For the muzzle flash: whether the `pos` stored in a flash slot is weapon-local or world (the POV draw
  multiplies a translation by the weapon matrix, which suggests local; the distance term in `strength`
  suggests world). It only changes `strength` by up to 0.5.
- For the tracer: what the global flag at `*(0x327670)+356` is that enables "follow the gun and square the
  age"; and the byte order of the tuned colour (taken as A,R,G,B from the palette of the other rows).
- `EMuzzleFlash` (id 31) and `ESentryMuzzleFlash` (id 181) were not read; the player's gun does not use them.
- The 8 script explosions with a null trigger: where their position comes from.

## Files left in the scratchpad

- `scratch/gal.py`: parser for `sav_gall1.gal` (`python3 gal.py` lists effects, `python3 gal.py <name>` dumps keys; `gal.pkey()` decodes a particle key).
- `scratch/fx/sav_gall1_effects.txt`: all 79 effects decoded.
- `scratch/fx/raw/sav_gall1.gal`, `sav_partic01.ssh`, `common.ssh`, `track.crp`, `ssm_mg.crp`: extracted files.
- `scratch/fx/partic_MAIN.png` (and `partic_MAIN_2x.png`): the particle atlas; `fx/partic/*.bmp` the 35 cut cells.
- `scratch/fx/tr_otrc.png` (also `tr_ytrc`, `tr_wtrc`, `tr_btrc`): tracer textures, enlarged.
- `scratch/fx/mf_flb1.png`, `mf_flb2.png`, `mf_fla5.png`, `mf_fl3d.png`, `mf_fl2d.png`: muzzle-flash textures, enlarged; `fx/common/*.bmp` all 66 images of `common.ssh`.
- Tools: `lsv.cpp` (list a VIV), `xv.cpp` (extract one file), `efd.cpp` (dump `ef`/`ps`/`sr` of track groups), `ev421.cpp` (events by id with `sr` references resolved), `grp.cpp` (records of one group), `strs.py` (ELF strings with addresses).
