# Character animation in DRIVING.ELF (Alpine Escape, MIS3): assets, formats, behaviour

Read-only research. "Read" = taken from the disassembly or decoded from the data files. "Inferred" = my
interpretation. Nothing under engine/src or docs was changed.

Companion files (same folder, scratch/):
- `anim_q3_chalet.md`: full chalet / pedestrian write-up (192 lines).
- `anim_q2q4_motion.md`: full dead-rider motion and foot-soldier write-up (155 lines).
- `anim_catalog.txt`: every animation of the 14 MIS3 banks with frame count, channel types, events.
- Tools: `relf.py` (joins `.dat`+`.rel` and parses the ELF), `eagl.py` (complete Python decoder of the bank
  format; `python3 eagl.py ax/sm.dat` prints a bank), `skel.py` (skeleton dump), `hx.py` (annotated hex with
  relocations), `sym.py '<regex>'` (DRIVING.SYM lookup), `q3el.cpp`, `q3rs.cpp`. Extracted files are in `ax/`.

---------------------------------------------------------------------------------------------------------

## 1. The assets and their formats

### 1.1 Files (all in DRIVING/MIS3.VIV; read)

| what | path | notes |
|---|---|---|
| bank list | `data\actors\anims\snow0.txt` | text; banks between `start` / `end`; **line order = bank number** |
| animation banks | `data\actors\anims\<bank>.dat` + `.rel` | driving 0, essm 1, fs 2, fsb 3, fsmg 4, mefs 5, ped 6, slp 7, sm 8, sr 9, srb 10, srmg 11, ssm 12, swmg 13 |
| event pairing | `data\actors\anims\ALookup.bin` | 18 word offsets, then per bank pairs (E index or -1, S index) (inferred from numbers) |
| skeletons | `data\actors\skeleton\<n>skel.o` | n = 0..8, complete ELF objects |
| models | `data\actors\models\<name><lod>.dat` + `.rel` | lod 1..3; `h_snow`, `h_snowt` (riders/soldiers), `p_fjack`, `p_fswet`, `p_mbord`, `p_mswet` (civilians), `c_bond`, `c_zoe`, `a_hand`, `a_ssm` |
| textures | `data\actors\textures\*.ssh`, `data\Render\Actors.ssh` | same `.ssh` as the rest of the driving game |
| weapons | `data\actors\weapons\ssmg.crp`, `bazooka.crp`, `ssm_mg.crp`, `ssm_gr.crp` (+ `.ssh`) | CARP, like vehicles |

A character is named by a string `<skeleton>.<model>.<head texture>.<body texture>.<scale %>`, e.g.
`2.h_snow.h_snow.t_snow.100` (riders), `1.p_fjack.b_fjacka.100` (female guest), `0.p_mbord.b_mborda.100`.

**None of this is the on-foot format.** The on-foot game (`src/assets/anim.hpp`: `SKELnnnn`, `05/04/06` entries,
quintic segments per scalar channel, 73-bone rig) and the driving game (EA "EAGLAnim" library, RTTI names
`Q28EAGLAnim...` in the ELF) share nothing at the file level.

### 1.2 Container: split ELF relocatable (read)

`.dat` is the ELF header plus `.data`; `.rel` is the rest of the same file (`.shstrtab`, `.strtab`, `.symtab`,
`.rel.data`, section headers). Concatenate the two and parse as ELF32 little-endian `ET_REL`. This is exactly the
`ELFd` + `ELFr` pair the port already reads out of `.crp` files (`ElfImage`, src/assets/carp_file.hpp), only stored
as two archive members instead of two CARP records. `.rel.data` entries are `R_MIPS_32`; symbol 1 is `.data`
itself, so a relocated word is an offset into `.data`. Skeleton `.o` files are whole ELFs with no relocations.

Defined symbols: `__AnimationBank:::<name>`, `__Skeleton:::Root`, `__Bone:::Root.<bone>` (value = bone index x 16),
`__Model:::<name>`, `__BBOX:::<name>`, `__EAGL::TAR:::tar_hhhh_*` / `tar_tttt_*` (head / body texture slots).
Undefined symbols in banks name the events: `event.Character_WeaponEvents_Fire`,
`event.Character_GotShotEvents_DropWeapon` (+ `_fireValue`, `_dropWeaponValue` parameters).

### 1.3 Skeleton (read; `skel.py`)

At `__Skeleton:::Root`: `u32 checksum`, `u32 0`, `u32 bone_count`, `u32 0`, then `bone_count` x 0x70 bytes:

```
+0x00 f32 scale[3]      +0x0C i32 parent (-1 root; a parent always precedes its child)
+0x10 f32 quat[4] xyzw  (bind rotation; identity for every body bone, non-identity only on RWeapon)
+0x20 f32 trans[3]      +0x2C i32 mirror partner bone
+0x30 f32 inverse bind matrix 4x4 (row 3 = translation)
```

Bone names come from the `__Bone:::Root.<name>` symbols.

| file | checksum | bones | used by |
|---|---|---|---|
| 0skel, 1skel | 0x00f01b27 | 24 | civilians (0 male, 1 female): Root, L/M/UTorso, Neck, Head, R/L Clavical-Shoulder-Elbow-Wrist-Index, L/R Hip-Knee-Ankle-Toe |
| 2skel, 3skel | 0x012c2dc4 | 30 | armed humans (riders, soldiers, Bond, Zoe): the 24 above plus RWeapon, RRing, RThumb, LWeapon, LRing, LThumb |
| 4skel | 0x010e044a | 27 | first-person hands (`a_hand`) |
| 6skel | 0x012c14c6 | 30 | hands + Weapon/Bolt/Clip |
| 7skel | 0x0154e657 | 34 | player sled hands + guns (`a_ssm`) |
| 5skel, 8skel | | 10, 8 | props |

The low 16 bits of the checksum are the "target checksum" stored in every animation channel (0x2dc4 in `sm`,
`essm`, `fs*`; 0x1b27 in `ped`, `slp`), so a loader can check an animation against a rig.

Units: the rig is in decimetres. `ActCharacter::GetBaseScaleFactor` (0x10d308) returns 0.1 (read); standing root
height is 10.46 to 10.86 rig units. World size = rig x 0.1 x scale% / 100.

Skeleton 2 body bone order (index: name): 0 Root, 1 LTorso, 2 MTorso, 3 UTorso, 4 Neck, 5 Head, 6 RClavical,
7 RShoulder, 8 RElbow, 9 RWrist, 10 RWeapon, 11 RIndex, 12 RRing, 13 RThumb, 14 LClavical, 15 LShoulder,
16 LElbow, 17 LWrist, 18 LWeapon, 19 LIndex, 20 LRing, 21 LThumb, 22 LHip, 23 LKnee, 24 LAnkle, 25 LToe, 26 RHip,
27 RKnee, 28 RAnkle, 29 RToe. Bind offsets are in `skel.py` output (e.g. MTorso (0, 1.705, -0.15), shoulders
+-1.65, elbow 3.0, knee -4.48, ankle -4.483).

### 1.4 Animation bank (read; `eagl.py` decodes all 303 animations of the 14 banks, every quaternion within 0.003 of unit length)

Bank object at `__AnimationBank:::<name>`: `u32 0x18`, `u32 count`, `ptr`, `ptr anim[count]`, `ptr name[count]`.
Names sort `E_...` (event tracks) before `S_...` (skeletal). **The game's animation index = position among the
`S_` names** (checked: every index table decodes to sensibly named clips).

An animation is a tree of typed nodes. Every node starts `u16 type, u16 target checksum`. Type numbers are the
switch in `EAGLAnim::MemoryPoolManager::NewFnAnim` 0x2647c8 (jump table 0x3ae990). Only six occur in MIS3:

**Type 15, CompoundChannel** (root of every clip; `GetLength` 0x2663b0):
```
+4 ptr attribute block   +8 u16 sub-channel count   +10 u16 frame count   +12 ptr sub[count]
```
Attribute block: `u32 n`, then n x `{u16 id, u16 size, u32 value or pointer}`. Every clip has id 1, a byte: 20
(`sm`, `fs*`, `sr*`, `driving`...), 16 (`essm`, `ped`, most `ssm`), 19 (`slp`). EAGL calls it FPS
(`FnCompoundChannel::GetFPS` 0x266aa0), but the game's poser does not use it (see 1.5).

**Type 1, RawEventChannel** (the only child of an `E_` clip): `+4 u32 n`, then n x 16 bytes
`{ptr event symbol, f32 frame, u32 0, f32 value}`. Each event appears twice: the event itself and its
`...Value` parameter (value 1.0).

**Type 13, KeyQuatChan** (`EvalSQT` 0x275228; 194 clips):
```
+4 ptr DeltaChan blob   +8 ptr u16 key_frame[nkeys]   +12 u16 nkeys   +14 u16 dof[nquat]
```
`nkeys` includes one terminator entry; real keys are `key_frame[0..nkeys-2]`, the first is 0 and the last is
`frames - 1`. Pose at frame f: find the key interval, decode the values at the lower key, decode one more row,
slerp (0x298478) by `(f - k0) / (k1 - k0)`.

**Type 11, DeltaQuatChan** (`EvalSQT` 0x274e88; 47 clips): `+4 ptr DeltaChan blob`, `+8 u16 frames`,
`+10 u16 dof[nquat]`. Same as type 13 with one row per frame and no key table.

**DeltaChan blob** (decoder 0x276820):
```
+0 u16 N (floats = 4 x nquat)   +2 u8 bits (8 in all MIS3 data; code also handles 4 and 16)
+4 N x { f32 min_delta, f32 scale, f32 initial }
then rows of N quantised deltas (bits wide; 4-bit rows are (N+1)/2 bytes, low nibble first)
```
`value[i]` at key 0 = `initial[i]`; each later key adds `q * scale[i] + min_delta[i]`. Values are quaternion
components x, y, z, w, already unit length; no renormalisation is needed before the slerp.

**Type 20, DeltaF3** (`EvalSQT` 0x26e4e0, `InitBuffersAsRequired` 0x26fc80; vec3 tracks = translations):
```
+4 ptr u16 dof[n]   +8 ptr u16 key_frame[] or 0 (0 = one value per frame)   +12 u16 nkeys (or frames)
+14 u16 n   +16 u8 block_bits b   +17 u8 nconst
+20 n x 36 bytes { f32 min[3], f32 range[3], u16 a[3], u16 c[3] }
then blocks; block stride = (6n + (2^b - 1) * 3n + 1) & ~1:
     n x u16[3] absolute:  v = u16 * range / 65535 + min
     (2^b - 1) rows of n x u8[3]:  v += u8 * (2 * range * c / 65535 / 255) + range * (2 * a / 65535 - 1)
then nconst x u16 dof (pad to 4), nconst x f32[3] constant values
```
Key index k lives in block `k >> b`, row `k & (2^b - 1)`. b = 3 everywhere. Linear interpolation between keys.

**Type 21, DeltaF1** (`EvalSQT` 0x2701b8, `InitBuffers` 0x2713f0; single floats): same header; records are 12
bytes `{f32 min, f32 range, u16 a, u16 c}`; stride `(2n + (2^b - 1) * n + 1) & ~1`; same arithmetic per float.
(Its constants block is not parsed by my decoder: `nc` is 1 or 2 in most clips; inferred to be the same layout
with one float each.)

**The dof numbers** are float offsets into the pose buffer, 12 floats per bone: scale at `12b`, quaternion at
`12b + 4`, translation at `12b + 8`. So quaternion dof 4, 16, 28... = bones 0, 1, 2...; F3 dof 8 = root
translation; F1 dofs 9 and 10 = root y and root z alone. Bones a clip does not list keep the skeleton's bind
values (inferred from `Skeleton::GetStillPose`; not traced).

### 1.5 Playback rate, blending, root motion

- `ActPoser` ctor 0x112928 (read): `+44 = 20.0`, `+48 = 0.05`, `+56 = 1.0` (time scale), `+52` = simulation dt.
  `AdvanceTime` 0x1145c0: `next_frame = frame + dt * 20 * time_scale` while that is below `total - 1`. So
  **every clip plays at 20 frames per second, interpolated**, one third of a frame per 60 Hz tick, and stops on
  the last frame (loops are restarted by the character code). The simulation runs 60 ticks per second
  (`Simulation+3516`, read by the fork). I found no write to `+44` after the constructor, so the per-clip
  attribute byte (16 / 19 / 20) appears unused; confidence fairly high, not certain.
- Cross-fade: `SetNewCrossFadeAnimation(bank, anim, 0.25)` 0x107d08; 0.25 s = 5 frames. `SetNewAnimation`
  0x107c68 is a hard cut.
- Root motion (partly read, 0x1130f8): when a clip starts the poser evaluates its first frame, takes the root
  bone's matrix and builds a correction that removes the root's initial X/Z offset and initial yaw (height is
  kept). The clip's root translation and rotation then move the actor relative to where it stood. A poser flag
  (`+0`) turns the correction into identity; which actors set it was not traced.
  `ActActor::SetSuppressAnimationTranslation` 0x10b180 drops the translation altogether (used for
  "claustrophobic" soldiers).

### 1.6 Models (partly read)

`__Model:::<name>` is the same EAGL Model object the port already walks for track and vehicle parts: draw list
`{0xA0000000, 0, n}` + n/2 x `{0xA000FFFF, chain*}`, chain = `{GeoPrim*, 0, DMA ret tag}` + VIF stream, material
through TAR objects (`hhhh` head, `tttt` body) and a `GeoPrimState` symbol. `h_snow1` has 48 chains of up to
about 48 vertices; its bounding box is (-9.6, -11.0, -2.0)..(9.7, 8.0, 2.1) rig units; the model trailer carries
the skeleton checksum (0x2dc4). The microcode symbol is `BondLitTextureAndShadow_Skin0__EAGLMicroCode`.

A skinned chain unpacks (observed in `h_snow1`, not verified against the VU program):
- `V4-32 x1` header (second word = vertex count), three `V4-8 x1` strip-end quads: as in the track format.
- `V4-16 x n` at 0x30 under `STMOD 1` (offset mode, base from an earlier `STROW`): quantised position xyz; the
  fourth component is 0xFFFF or a small rising number.
- `V4-16 x n` at 0x60: `u, v, boneA, boneB`. The two bone values are multiples of 3 (matrix row offsets);
  equal values = rigid vertex.
- `V4-32 x n` at 0x90: three floats of magnitude about 1e-4 and an integer. Not understood (normals and/or
  the blend weight).

**Not decoded:** the position scale and row offset, the blend weight, and how the bone values (some above 87, so
not simply bone x 3 on a 30-bone rig) map to bones. This is the open item of the whole format.

### 1.7 What a loader has to do, and reuse

1. Join `.dat` + `.rel` (or read `.o`), parse the ELF, apply `.data`-relative relocations: **reuse `ElfImage`**
   (give it the two byte ranges instead of the two CARP records).
2. Skeleton: 16-byte header + 0x70-byte bones + names from symbols. New, about 60 lines.
3. Bank: bank header, name table, Compound, KeyQuat, DeltaQuat, DeltaF3, DeltaF1, RawEvent. New, about 300
   lines of C++; `eagl.py` (about 150 lines of Python) is a working reference to port line by line.
4. Sampler: frame -> per-bone local (quat, translation); bones not in the clip from the bind pose; local to
   global by parent chain; times inverse bind for skinning. `Quat`, `slerp`, `quat_trans_to_mat` and the palette
   idea from `src/assets/anim.*` can be reused; `AnimSeq` / `AnimChannel` / `AnimScript` / `CharacterBank`
   cannot (different curve model, different rig, different container).
5. Player: 20 fps clock, hard cut or 5-frame cross-fade, hold last frame, events by frame.
6. Mesh: either decode the actor models (chain walker and `.ssh` reader exist; the skinned vertex layout of 1.6
   is the unknown), or keep the borrowed on-foot skins and retarget (see section 5).

---------------------------------------------------------------------------------------------------------

## 2. Dead and wounded riders

Details and addresses: `anim_q2q4_motion.md`. All "read" unless marked.

### 2.1 Clips (bank 8 `sm`, skeleton 2; frames at 20 fps)

| clip | S index | frames | seconds | content |
|---|---|---|---|---|
| `S_SM_D_Idle_Loop` | 7 | 19 | 0.95 | |
| `S_SM_D_Bump` | 0 | 12 | 0.6 | root y/z bob |
| `S_SM_D_Fire0..3` | 3..6 | 20 each | 1.0 | |
| `S_SM_D_InjQuick0` | 9 | 20 | 1.0 | root y -0.19..0.26, z -0.33..2.45 rig units |
| `S_SM_D_InjLong0` | 8 | 40 | 2.0 | root y -0.33..0.73, z -0.28..2.34 |
| `S_SM_D_Injury0` | 10 | 22 | 1.1 | |
| `S_SM_D_Injury1` | 11 | 43 | 2.15 | |
| `S_SM_D_Injury2` | 12 | 63 | 3.15 | |
| `S_SM_D_LeanL/R_In, _Loop, _Out` | 13..18 | 4, 6, 10 | | root x +-2.39 |
| `S_SM_D_RTF2Relax`, `Relax2RTF` | 19, 20 | 10, 9 | | |
| `S_SM_D_Sniped0`, `Sniped1` | 21, 22 | 46 each | 2.3 | 21 bones; **no root translation**; translation track on bone 10 (RWeapon) |
| `S_SM_D_Explosion0`, `Explosion1` | 1, 2 | 55, 86 | 2.75, 4.3 | root translation constant zero |

Events: `E_SM_D_Sniped0/1` DropWeapon at frame 1; `E_SM_D_Explosion0/1` DropWeapon at frame 10 / 5;
`E_SM_D_Fire1` Fire at frames 0, 2, 4, 10, 12, 14, 16, 18 (8 shots); `Fire2` at 6, 8, 10, 12, 14 (5 shots);
`Fire3` at 0, 2, ..., 18 (10 shots). `Fire0` has no event track, so it fires nothing (this settles the open
question in docs/driving-riders.md).

Bank 1 `essm`: `D_Bump0` 19, `D_Idle0` 39, `D_InjLong` 30, `D_InjQuick` 21, `G_Bump0` 16, `G_Death0` 35
(1.75 s), `G_Idle0` 40, `G_InjLong` 54, `G_InjQuick` 17 (S indices 0..8 in that order).

### 2.2 Hit reaction

Random pick of InjQuick0 / InjLong0 / Injury0 / Injury1 / Injury2 (two-seater: InjQuick / InjLong of the seat),
cross-faded in over 0.25 s. Every further hit starts a new random pick through `StartNewCrossFade` 0x1075e0.
When the clip ends the state returns to Neutral and idle / arming resume with hard cuts. Sound `HGrunt`. The
rider stays seated: these clips move the root by at most about 25 cm.

### 2.3 Single-seat rider killed

`DoDying` 0x11efd8 runs once, then the state is Dead (22):
- frame = the sled body's matrix at that moment; velocity = sled velocity; flags detached (+284) and
  ground-collide (+288).
- Shot: `v = 0.25 * v_sled + right * rand(-1..1)`, `v.y += 6`; clip `S_SM_D_Sniped0` or `1`, hard cut.
- Sled destroyed under him: `v = v_sled + right * rand(-2.5..2.5)`, `v.y += 10`; clip `S_SM_D_Explosion0/1`.
- Every tick (`AICharacter::Execute` 0x118af0, dt = 1/60): `v.x, v.z *= 1 - 0.5 * dt`; `v.y -= 13 * dt`;
  `p += v * dt`. Floor = ground height at p minus 0.35. Below the floor: `p.y = floor`,
  `v = (0.25 vx, -0.3 vy, 0.25 vz)`. No stop test; the bounces die out.
- Orientation stays the sled's orientation at death. Nothing spins the body: **not a ragdoll**. The tumble is the
  canned 2.3 s clip played on that ballistic, fixed-orientation frame, then the last frame is held for good
  (`DoDead` is empty; no fade or removal was found).
- The gun leaves the hand through the DropWeapon event at frame 1; in the Sniped clips bone 10 (RWeapon) also
  has its own translation track. The dropped gun's later motion was not read.

### 2.4 Two-seat sled

Riders are never detached. Gunner killed: 0.25 s cross-fade to `S_ESSM_G_Death0`, held on its last frame, sled
weapons off. Driver killed: cross-fade to `S_ESSM_D_InjLong`, held; sled disabled and coasts. Both keep riding
the sled.

### 2.5 Aiming and the turret (read; port status in docs/status.md)

- Gunner: `AICharacterEnemySSnow::DoAiming` 0x120160 rotates the actor every tick by
  `-turret + heading(sled) - heading(actor)` turns through `ActActor::RotateActor` 0x10afc0, so he faces along
  the turret. The turret angle is vehicle AI +564.
- `AIGroundVehicle::TurnTurret` 0x12f170: target angle = acos(bullet direction . sled forward) / 2 pi, taken as
  1 minus that when (direction x forward).y < 0; if the model has `TURRET_RANGE` (four floats, two spans in
  degrees) the target must lie in one of them; step 0.005 turn a tick the short way, snapping inside one step;
  byte +568 "on target" = angle equals target. It then hands the angle in whole degrees to the model
  (0x1a2630 with arguments 16 and 8).
- Single-seat rider: `TargetIsInRange` 0x11f528 stores the target's bearing in turns at +356 and passes inside
  +100 (range squared) and one third of a turn. `TargetIsAcquired` 0x11f768 compares the weapon's heading
  (`ActActor::GetWeaponPosition`) with the target's: +132 = which side, acquired inside 0.00556 turn.
  `DoAiming` 0x11ead0: neck angle +360 steps 3 degrees towards -360 x bearing when more than 1.5 off, clamped
  to +-90; shoulder angle +364 steps +2 or -2 by +132 while not acquired, clamped to -70..120; two blend
  weights +368/+372 move by rates +376/+380 and stop at 0 and 1; in range, the neck's rate is set to +0.05 or
  -0.05 each time a counter passes a random hold of 0 to 179 ticks. Overrides: neck = rotation(-25 degrees
  about x) with rotation(+360 about (0, 0.57, -0.82)); shoulder = rotation(-100 about x) with rotation(+364
  about (0.1, 0.2, -0.4)); passed to `ActActor::SetGlobalPoseOverrides` (both, weapon 1) or
  `SetGlobalPoseOverride` (neck only). The order of the two rotations and the handedness of the helper
  0x2d11c8 were not settled.

---------------------------------------------------------------------------------------------------------

## 3. The chalet guests

Details, tables and trigger positions: `anim_q3_chalet.md`. "Read" unless marked.

- They are neither AI elements nor scripted actors. They are `AICharacterPedestrian` "special peds" (vtable
  0x36a140, ctor 0x125ad8, pool of 16 made by `Init` 0x125bb8), spawned from **road-network segments** of the
  track file: CRP group `RNgp`, segment record `rs` (100 bytes) with `u16 +80 & 0x100` and special id at
  `u8 +89`; position = node `u16 +14`; facing = `vec3 +64`.
- Per id a 76-byte record at 0x36a2c8 + id * 76: `+0` idle clip, `+4` up to 8 vehicle-react clips, `+36` up to 8
  noise-react clips, `+68` continue flag, `+72` model string. Special peds play from bank 7 `slp`.

Six guests, three seated couples (clips at 20 fps; root translation in rig units, x 0.1 = metres):

| id | position (x, y, z) | faces (x, z) | model | idle, looped | react |
|---|---|---|---|---|---|
| 1 | 1875.30 -241.80 11.71 | -0.990 -0.139 | `1.p_fjack.b_fjacka.100` | `S_SLP_Fem_Sitting0` (61) | `S_SLP_Fem_React0` (31): root (-0.8, 6.3, -5.2) -> (-32.1, 1.2, 13.9), a 3.7 m dive to the floor |
| 2 | 1859.53 -237.33 22.90 | 0.342 0.940 | `1.p_fjack.b_fjackb.100` | `Fem_Sitting1` (81) | `Fem_React1` (31): root moves 0.4 m, rises 0.3 m (recoil in the seat) |
| 3 | 1854.75 -237.33 32.38 | -1.000 -0.017 | `1.p_fswet.b_fsweta.100` | `Fem_Sitting2` (61) | `Fem_React2` (31): root y/z only, about 0.1 m |
| 4 | 1873.68 -241.80 10.22 | -0.309 0.951 | `0.p_mbord.b_mborda.100` | `Male_Sitting0` (61) | `Male_React0` (51): root (1.0, 9.2, -3.4) -> (31.8, 9.8, -0.1), a 3.1 m lunge sideways |
| 5 | 1858.71 -237.33 23.66 | 1.000 -0.017 | `0.p_mbord.b_mbordb.100` | `Male_Sitting1` (61) | `Male_React1` (31): about 0.1 m |
| 6 | 1853.98 -237.33 32.87 | 0.982 0.191 | `0.p_mswet.b_msweta.100` | `Male_Sitting2` (61) | `Male_React2` (21): no root motion |

`slp` S indices: Fem_React0..2 = 0..2, Fem_Sitting0..2 = 3..5, Male_React0..2 = 6..8, Male_Sitting0..2 = 9..11.
Each Sitting clip holds the root at a constant offset that equals the first frame of the matching React clip,
so sit -> react is continuous. So only two of the six really leave their seats (guests 1 and 4, the couple at
the first table); the others flinch in place. What the poses look like (cocktail glass, etc.) was not rendered.

Behaviour:
- `Manage` 0x1262f0 spawns a guest when Bond is 130 to 250 units away horizontally and frees it beyond 250.
- Idle: the Sitting clip is restarted each time it ends, no blend.
- Trigger is **per character, by proximity of a vehicle, not a script event**. `HandleInterrupts` 0x128cd8, every
  4th tick: `ThreatenedByVehicle` 0x129bc8 (only when Bond is within 100 units; tests the nearest vehicle within
  31.6 units, AI sleds included) -> `CheckVehicleThreat` 0x129d80 fires when height difference <= 5, distance
  <= 35, the ped is inside the vehicle's corridor (half-width + up to 2.5, widening inside 15 units ahead),
  distance <= speed * 1.1 + 2.5, and the ped is within 45 degrees ahead of a forward-moving vehicle. A noise
  record of kind 2 or 3 in range (gunfire, table 0x32b768) triggers the same reaction.
- Reaction: optional voice, then the one React clip. Guest 4 (`+68` = 0) freezes on its last frame. The other
  five continue to pedestrian state 3; what they then show is statically ambiguous (not determined).
- Guests cannot be shot and are never hit by the sled.

Script (alps-script.txt): the sled **is** on a scripted path. el#288 (trigger 287 at the door, 1831.5 -237.1
57.4) runs `EControlToSpline(0, AISp::1568)`, throttle 0.5, immunity on, cull factor 0.25; released by
`EEndControlToSpline` + `EControlToCPU` in el#289 (trigger 288) or el#119 (trigger 118). Breakage is one trigger
per object: door el#67/68, rails el#62/63, window el#58 and panes el#64/65, fences el#43..50
(`EWakeupSmackable` / `EPlaySystemAnim`). Cameras: el#140 (`EPlayCameraSpline` AISp::672 and ::896, letterbox,
activates AIEl::512), el#107, el#129, el#173, el#118. Audio: el#178 speech `SNO_R_BOND_10`; el#179
`EStreamEvent("NIS", "chalet")`.

Port today: the six guests are read from the track's `rs` segments (flag 0x100, id byte +89) and drawn with
their own models and `slp` clips: the Sitting clip looped, then the React clip cut to when `CheckVehicleThreat`
(above) fires for the player's sled, or a noise is heard, held on its last frame. Noise (range test 0x140218,
table filled at 0x140110): heard when distance squared - 1 <= 625 (kind 2) or 1225 (kind 3); the port raises
kind 2 at the gun for each of the player's shots and kind 3 at each blast (which kind is which is inferred).
Enemy sleds trigger the reaction too (with the player sled's half width; their own was not read). Not done: the every-4th-tick cadence, the reaction voice, what follows the React clip. The model, idle and
react of each id are a table in session_drive.cpp copied from 0x36a2c8.

---------------------------------------------------------------------------------------------------------

## 4. Foot soldiers (`AICharacterEnemyGround`, vtable 0x368648; read)

Bank by weapon: `ssmg` -> `fsmg` (bank 4), `bazooka` -> `fsb` (bank 3); deaths always from `fs` (bank 2); scripted
entrances from `mefs` (bank 5, table 0x327ac8, chosen by AIEl +0x70 codes 31..48; otherwise the soldier stands in
`DefaultPose`). Frames at 20 fps in brackets.

| state | fsmg | fsb |
|---|---|---|
| stand | `DefaultPose` (4) | `DefaultPose` (2) |
| arm / unarm | `Relax2RTF` (31) / `RTF2Relax` (31) | `Relax2SRTF` (25) / `RTF2Relax` (43) |
| fire | random of Fire1 (36, 12 shots), Fire0 (25, none), Fire2 (26, 8), Fire3 (16, 2), Fire0, Fire4 (21, 8) | `Fire0` (60, 1 rocket at frame 24) |
| fire at a target above | `FireUp0/1` (26, 10 shots) | `FireUp0` (138, 3), `FireUp1` (180, 5) |
| reload | `Reload0` (70) | none |
| turn | `StandTurnL45/R45` (10) | `StandTurnL45/R45` (15) |
| run | `Run0` (13) | `Run0` (10) |
| vehicle threat | `Duck` (31), `DuckFire` (31, 9 shots), `SideStepL/R` (16), `SideStepFireL/R` (16, 6) | |
| hurt, by zone, 0.25 s cross-fade, back to Armed | `InjAbdo0` (63), `InjHead0` (34), `InjUpBodyL0/1/2` (66/41/51), `InjUpBodyR0` (56), `InjLegL0` (61), `InjLegR0` (56) | `InjAbdo0` (43), `InjHead0/1` (35), `InjUpBodyL0/1/2`, `InjUpBodyR0`, `InjLegL0/1`, `InjLegR0` |

Death (bank `fs`): head-zone damage x1000, always lethal. Explosion or vehicle damage: random
`S_FS_DeathExplosion0..6` (60, 57, 67, 43, 69, 59, 85 frames; root travels up to 5.3 m). Otherwise zone table
0x326b38: `DeathAbdo0..4` (40, 54, 64, 90, 75), `DeathHead0/1` (55, 101), `DeathUpBodyL0` (36), `L2` (43), `R0`
(25), `DeathLegL0` (30), `DeathLegR0` (59); a head hit takes a random body death 75% of the time. Soldiers flagged
"claustrophobic" (AIEl +0x74 in {1, 4, 5}) use only LegL0 / UpBodyL0 / L2 / R0 with root translation suppressed.
Every `E_FS_Death*` drops the weapon at frame 1. The corpse stays on the last frame. Unlike the rider clips, the
soldier deaths carry real root motion (e.g. DeathAbdo0: hip from 1.05 m high to 0.19 m, 1.4 m backwards).

Port today (session_drive.cpp, alpine_escape.cpp): soldiers are drawn with `h_snow` / `h_snowt` (character table
0x327ba8 entries 21..23, picked by the record's word at +0x5C; that link is inferred from the values). A script
soldier's state machine runs in the session on the clips (section 4a); the mission code keeps his health, takes
his position and facing from it (`guard_puppet`) and resolves each Fire event as one shot (`guard_shot`).
Soldiers the port stages itself (checkpoint starts) keep the simple stand / arm / fire / hurt / die set.

### 4a. State rules (read at the addresses given; full notes were returned by the research pass, not kept on disk)

- **Frame.** Each clip plays in a frame (position, yaw). When a clip replaces another, the port moves the frame so
  the new clip's first root pose lands on the old clip's current one; that is how an entrance, a turn, a
  side-step and a run carry the soldier. That the original's poser does the same is inferred from its
  behaviour (`CurrentPositionRotateY` 0x10af10 rotates the poser's "initial" transform), not read.
- **Armed** (`DoArmed` 0x11bbf0), in order: out of range (75 units; `TargetIsInRange` 0x1191e8) -> `RTF2Relax`;
  clip of 25 empty (machine gun only; one round per fire *animation*) -> `Reload0`; weapon bone more than 12.5
  degrees off the target bearing (`TargetIsAcquired` 0x11cd68) -> turn; `AvoidThreat` -> duck / side-step; fire
  flag on and 60 ticks since the last fire animation started -> a fire clip (first always `Fire1`, then the
  table of six; `FireUp0/1` when the target is more than 30 degrees above).
- **Turn** (`DoAiming` 0x11bf80): one 45-degree clip a side whatever the angle, and every tick the frame is
  rotated about the soldier by (weapon error) x dt x 10. `DoFiring` 0x11c070 does the same at x 0.5. Nothing
  else turns him. The port picks the clip whose own root rotation reduces the error.
- **Shots.** Every `Character_WeaponEvents_Fire` event of any clip is one shot (accuracy roll, 10 points):
  `Fire1` 12, `Fire2` 8, `Fire3` 2, `Fire4` 8, `Fire0` none. This replaces the port's one shot per burst and
  is several times the damage. The event handler itself was not re-read in this pass.
- **Run from a vehicle** (`HandleInterrupts` 0x11c640, `ThreatenedByVehicle` 0x11cf80, `DoRunning` 0x11c2c0):
  only soldiers whose record word +0x58 is not 10. Any vehicle (player or AI) whose corridor he stands in
  (half width + 6 to each side, 4 lengths ahead and behind, moving or not) sends him running: `Run0`
  cross-faded in, turning (gain 10) toward a point 3 units out of the corridor on his side, the clip's root
  travel moving him, looped until the corridor is clear, then Armed. The sled's half width 0.6 and length 3
  are the port's; the wall probe of the escape point is not done; AI sleds count.
- **Duck / side-step** (`AvoidThreat` 0x11d608): only machine-gunners the script named in `ESetAvoidZone`, in
  auto-drive. When the player's aim passes through his body (or 1 tick in 100 anyway): half the time when the
  aim is high, `Duck` or `DuckFire`; otherwise a `SideStep` left or right at random, plain or firing. The
  original steps back when he has left the zone (the firing trigger's centre and radius); the port does not
  keep the zone and answers every step out with one back. The body volume tested is the port's.
- Not done: the fall when the ground drops 2 units (`S_FS_DeathFall0`), the wall push-back, workers
  (`DoWandering`), and a line-of-sight rule the original does not have (the port still refuses a shot through
  a wall).

Weapons: `data\actors\weapons\ssmg.crp` / `bazooka.crp` (+ `.ssh`) are small vehicle-style CARP models that
`build_vehicle_parts` reads as they are (ssmg one part, bazooka two: launcher and rocket). Drawn on the
`RWeapon` bone with no extra transform, which puts the gun between the hands along the aim in the fire clips
(checked with `nfactor ... --weapon=ssmg`); that the game applies no offset of its own is not read. On a death
clip's DropWeapon event (frame 1) the port lets the weapon fall straight down to the ground; the original's
dropped-weapon motion is not read. The bazooka's rocket is not drawn.

Mounted-gun soldiers use `swmg` (Idle0 30, Fire0/1/2, Death0 85, Death1 50); `sr*` are the Paris/other-mission
sets and are not used by MIS3's foot soldiers (inferred from the bank choice above).

---------------------------------------------------------------------------------------------------------

## 5. What the port should build, in order

1. **EAGLAnim reader + sampler** (ELF join via `ElfImage`, skeleton, bank, four channel types, events, 20 fps
   player with hard cut and 5-frame cross-fade). About 450 lines of C++ plus a validation pass (all 303 clips,
   quaternion length). Everything else depends on it. Low risk: the Python reference decodes every clip.
2. **A way to draw the pose.** Two routes:
   - a. Retarget onto the borrowed on-foot rig (fast, about 200 lines): the driving rig's bind pose has identity
     rotations on every body bone, so a bone's global rotation in a clip is its rotation away from a T-pose;
     map the 24 named bones to the on-foot rig's equivalents and apply that rotation on top of the on-foot
     bind. Risk: the two bind poses may not match (arm roll, A-pose), giving twisted limbs; root height scales
     by 0.1.
   - b. Decode the real actor models (`h_snow`, `p_*`): chain walker and textures exist; the skinned vertex
     layout (weights, bone numbering, position scale) is not decoded yet. Unknown size, at least 400 lines and
     another research pass on the VU microcode. This is what gives the real look of riders and guests.
   Recommend (a) first to fix the three complaints, (b) as a follow-up.
3. **Dead single-seat rider** (complaint 1; about 80 lines once 1 and 2 exist): replace `advance_fall`'s spin
   model with section 2.3: frozen sled orientation, the listed velocity, gravity 13, drag 0.5, bounce
   (0.25, -0.3, 0.25), floor = ground - 0.35, `Sniped0/1` or `Explosion0/1` hard cut, hold last frame, drop the
   gun at the event frame. Two-seater: cross-fade to `G_Death0` / `D_InjLong` and keep them on the sled.
4. **Hit recoil** (complaint 2; about 40 lines): on each damaging hit, random hurt clip with a 5-frame
   cross-fade; return to idle when done. Also seated idle, lean and fire clips come for free (`Idle_Loop`,
   `LeanL/R`, `Fire0..3` with shots on the event frames).
5. **Chalet** (complaint 3; about 250 lines): read the special `rs` segments from `RNgp` (six guests with
   position and facing), model strings from the table, loop the Sitting clip, corridor / speed trigger of
   section 3 (or simply distance <= speed * 1.1 + 2.5 inside the sled's path), play the React clip with root
   motion, hold. Drive the player sled along `AISp::1568` at throttle 0.5 between triggers 287 and 288/118 if
   the port does not already, and check the breakable triggers against the list.
6. **Foot soldiers** (about 120 lines): DefaultPose / Relax2RTF / Fire set / zone hurt / zone death from
   section 4, with shots on the event frames.

## 6. Not determined

- Skinned vertex format of the actor models (weights, bone numbering, position scale); the VU program was not
  read.
- Whether the attribute byte (16 / 19 / 20) is ever used as a frame rate; the poser's 20.0 looks fixed.
- Exactly which actors disable the initial root correction (poser flag +0), and the matrix product order when
  root motion is combined with the character frame.
- The DeltaF1 constants block and how bones missing from a clip are filled (assumed bind pose).
- What the React and Sitting poses look like; "dive" for guests 1 and 4 rests on clip names and root travel.
- What five of the six guests do after their React clip (state 3 target never written for special peds).
- The dropped weapon's motion; whether corpses are ever culled; where `S_FS_DeathFall0` is used.
- Why the floor is ground - 0.35 (probably the rig's root offset); where the seat-marker offset enters the
  rider transform.
- Whether the chalet furniture is static or smackable; `EPlaySystemAnim` argument meanings.
