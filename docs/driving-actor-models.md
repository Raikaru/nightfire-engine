# Skinned character models of DRIVING.ELF (MIS3 actors): format, skinning rule, proof

Read-only research; nothing under engine/src or docs was touched. Everything is in
`scratch/models/`.

Evidence labels used below:
- **[proof]** verified by the rendered images (a wrong reading would visibly break the figure).
- **[data]** read from the files and checked numerically over all 17 parsed models (1 to 3 LODs of
  `h_snow`, `h_snowt`, `p_fjack`, `p_mbord`, plus `p_fswet1`, `p_mswet1`, `c_bond1`, `c_zoe1`, `a_hand1`).
- **[code]** read in the MIPS disassembly.
- **[inferred]** my interpretation, not checked.

I did **not** read the VU1 microprogram (`BondLitTextureAndShadow_Skin0__EAGLMicroCode`). The skinning rule
rests on the data plus the rendered proof, not on the microcode.

## 0. Result in one paragraph

A model is the same EAGL Model / draw-list / GeoPrim / DMA-chain object the port walks for vehicles in
"linked geometry" mode, but each packet has a different vertex layout: unique vertices (quantised **bind-pose
model-space** position, UV, unit normal) plus a per-packet **bone palette** (skeleton bone indices) and a
per-packet **weight table** of up to 30 rows, each row = up to 3 (palette entry, weight) pairs. A vertex names
one weight-table row. Skin matrix of a bone = `inverse_bind * global`. Model space = skeleton bind space
(decimetres, Y up, character faces +Z, its right hand at -X). With this, `h_snow1`, `h_snow3`, `p_fjack1`,
`p_mbord1` and `c_bond1` render as clean textured humans in animation poses.

**Side finding that affects the earlier animation report:** the key table of KeyQuat / DeltaF3 / DeltaF1
channels is read off by one in `eagl.py` and in `anim_report.md` section 1.4. See section 6.

## 1. File layout (h_snow1; offsets are `.data` offsets after joining `.dat` + `.rel`)

### 1.1 Symbols [data]
`__Model:::h_snow1` (0x12c0c), `__BBOX:::h_snow1`, `__EAGL::TAR:::tar_hhhh_5545` (head texture slot),
`__EAGL::TAR:::tar_tttt_27870` (torso slot). Guests have a single `tar_bbbb_<n>` (whole body). Undefined:
`__const int:::EAGLAnimationBuffer`, `BondLitTextureAndShadow_Skin`, `..._Skin0__EAGLMicroCode`, the
`gpModelMatrix` / `gpModelViewProjectionMatrix` matrices, `GAME::ActorLightSources`, `PositionalLights`,
`CharacterOptions`, `CharacterLightingDullProps`, and one `GeoPrimState` (`ABM_BLEND`, `ATM_ALWAYS`,
`SetCullEnable=true`, `SetTextureEnable=true`, `PT_TRIANGLESTRIP`) shared by every packet.

### 1.2 Model object (at the `__Model:::` symbol) [data]
```
+0x00 ptr state block           +0x0c f32[16] identity matrix
+0x4c f32[4] quantisation range S = (38.659, 43.994, 8.300, 1)   (= 4 x max |bbox| per axis)
+0x5c f32[4] S / 2
+0x6c f32[4] bbox min           +0x7c f32[4] bbox max           +0x8c centre xyz, radius
+0xb4 ptr name "h_snow1"        +0xbc ptr texture-slot table: {ptr "hhhh", 1, ptr TAR}, {ptr "tttt", 1, ptr TAR}
+0xcc ptr draw list             (same offset the port uses for vehicles, kDrawListOffset)
+0xd8 u32 skeleton checksum, low 16 bits (0x2dc4 = 2skel/3skel, 0x1b27 = 0skel/1skel, 0x044a = 4skel)
```

### 1.3 Draw list [data]
`{0xA0000000, 0, 0x60}`, `{0xA0000001, 0, 0x5e}`, then 47 x `{0xA000FFFF, chain*}`. The extra
`0xA0000001` record is new compared with vehicle lists (the port's list scanner expects the pairs to start
right after the first three words, so it will reject this list as it stands).

### 1.4 Chain, GeoPrim, command list [data]
`chain* -> {GeoPrim*, 0}`. GeoPrim = `{ptr command list, 0, sym BondLitTextureAndShadow_Skin, 0x30, 0, ptr name
"__GPRenderMethod_h_snow1_<n>_name"}`. The command list sits just before the GeoPrim and is the usual EAGL
render-method stream. For the first packet of a group it is:
```
01000000 <microcode sym>
03000001 <0x40000000 | TAR offset>          texture (note the 0x40000000 flag on the relocated word)
0e000000
0b000008 <EAGLAnimationBuffer sym> <n> <ptr u32 bone[n]>   <-- the bone palette
   + 8 VIF words ending in UNPACK V4-32 x(4n) at absolute VU address 0x22  (4 rows per bone)
05000004 8 <gpModelMatrix> ... UNPACK x4 @1      05000004 8 <gpModelViewProjection> ... @5
05000004 8 <gpModelMatrix> ... @9                07000004 0x10 <GeoPrimState> ... @0x0d
05000004 0xe <ActorLightSources> ... @0x15       05000004 0x10 <PositionalLights> ... @0x1c
05000004 2 <CharacterOptions> ... @0x24          06010004 0xe <TAR> ... @0x25
05000004 2 <CharacterLightingDullProps> @0x2c    0f000000
04000002 <ptr>  -> {0x50000000 call, ptr geometry packet}
```
The geometry packet is a DMA `ret` tag (`0x6000 | qwc`) + VIF stream. It is found through the `04` command
exactly as the port's `Decoder::geometry_tag()` already does. (The DMA tag that follows a chain header inline
is the *next* chain's geometry, as in the other linked files.)

Packets without a `0b` command, a texture command or a weight-table unpack **inherit** them from the previous
packet in draw-list order (the data stays in VU memory). In `h_snow1` 15 of 47 packets carry a palette; packets
0..9 use the head texture, 10..46 the torso texture.

### 1.5 Geometry packet [data], layout confirmed by [proof]
| VIF | VU address | content |
|---|---|---|
| `UNPACK V4-32 x nw` | 0x04 absolute | **weight table**, only in packets that start a group. Row = 3 words + 0. Each non-zero word is a float weight whose **low byte is the palette offset x 4**: `palette_index = (w & 0xff) / 4`, `weight = float(w & 0xffffff00)`. Weights of a row sum to 1 (all 10195 rows checked). |
| `UNPACK V4-32 x1` | 0x00 +TOPS | header `{nout, nv, nbones, nw}`: strip-ordered output vertices (<= 48), unique vertices, palette size, weight rows (<= 30) |
| 3 x `UNPACK V4-8 x1` | 0x2d..0x2f | cumulative strip ends in output order, `byte / 3`, 0-terminated (same as track/vehicle) |
| `STROW 1.0 x4`, `STMOD 1`, `UNPACK V4-16 x nv` (unsigned) | 0x30 | position `u16 xyz`; 4th = blend index x 7 when it changes, 0xffff = same as previous vertex (redundant with the 0x90 stream) |
| `STMOD 0`, `UNPACK V4-16 x nv` (**signed**) | 0x60 | `u, v, slotA*3, slotB*3` |
| `UNPACK V4-32 x nv` | 0x90 | `f32 nx, ny, nz` (pre-divided normal), `u32 blend index x 7` |
| `MSCNT` | | |

- Position: `p[c] = (u16[c] - 32768) / 65536 * S[c]` with S from Model+0x4c. The bind-pose bounding box of the
  decoded vertices equals the file's bbox to the last printed digit for every model. [data]
- Normal: `n[c] = f32[c] * S[c] * 128`; unit length (1.00..1.00) on every vertex of every model. [data]
- UV: `s16 / 4096`, origin top-left (image row 0 = v 0). Range 0..1 in all models except `h_snowt3`
  (down to -0.65, so textures must wrap). [data], orientation and scale [proof]
- Blend index: `row = word / 7` into the weight table (inferred reason for the 7: the VU builds one blended
  4-row position matrix + 3-row normal matrix per weight row). [data] for the value range, [inferred] for why.
- Output slots: the `nv` vertices are unique; each is copied to output positions `slotA` and `slotB` (equal
  when it is used once). Filling `out[slot] = vertex` leaves no hole and no conflict in any packet. The strips
  then index `out[]`. [data]
- No vertex colours. No per-vertex alpha.

### 1.6 Materials and textures
- TAR symbol `tar_<slot>_<n>`: slot `hhhh` = head, `tttt` = torso, `bbbb` = body. The texture file is chosen by
  the character string (`2.h_snow.h_snow.t_snow.100` = skeleton 2, model `h_snow`, head `h_snow.ssh`, torso
  `t_snow.ssh`; guests `1.p_fjack.b_fjacka.100`). [data] + `ActModel::SetTexture(int, TextureBodyParts, TAR)`
  exists by name.
- Every actor `.ssh` holds exactly one 8-bit indexed image (directory name `.\te`), 128x128 heads and guest
  bodies, 128x256 torsos, 256x256 for `t_bondt`. `nf::parse_ssh` reads them as is. All texels are opaque. [data]
- So there are no cut-out or translucent parts in these models; `ABM_BLEND` is there for the whole-character
  fade (`ActCharacter::SetAlpha`). [inferred]

### 1.7 LODs [data] for the files, [code] for the selection
| model | packets | unique verts | triangles |
|---|---|---|---|
| h_snow1 / 2 / 3 | 47 / 25 / 12 | 1766 / 887 / 420 | 1405 / 763 / 334 |
| h_snowt1 / 2 / 3 | 47 / 25 / 12 | 1784 / 867 / 440 | 1394 / 778 / 361 |
| p_fjack1 / 2 / 3 | 23 / 14 / 6 | 787 / 458 / 214 | 716 / 400 / 164 |
| p_mbord1 / 2 / 3 | 23 / 12 / 6 | 810 / 420 / 230 | 718 / 366 / 174 |
| c_bond1, c_zoe1 (one LOD only) | 42, 44 | 1510, 1589 | 1320, 1433 |

Each LOD is a complete, independent model file with its own quantisation range, same skeleton, same textures.
`c_bond1` has no lower legs (cut at the knee; he is only seen seated).

Selection, `ActCharacter::Draw` 0x10d320 with 0x1ad0b8: `m = (max(0, |camera - actor|) * k)^2`, where `k` is a
float at +48 of the active view object. Not drawn if `m > 0.12`. LOD index 0 by default, 1 if `m > 0.0011`,
2 if `m > 0.003`; forced to 0 when the ActModel's field +72 is 1 (inferred: single-LOD models). I did not find
what sets `k`, so the distances in world units are unknown (ratios: LOD2 starts at 1.65 x the LOD1 distance,
culling at 10.4 x).

## 2. Skinning rule

```
# per model
S = model.scale                              # Model+0x4c
# per packet (palette and weight table inherited from the previous packet when absent)
palette[k]  = skeleton bone index            # from the 0b command
wtab[r]     = [(palette[(w & 0xff)/4], float(w & ~0xff)) for the non-zero words of row r]   # 1..3 entries
# per vertex i
p = (pos_u16[i] - 32768) / 65536 * S         # bind-pose model space, rig units
n = nrm_f32[i] * S * 128                     # unit normal, bind pose
r = blend_word[i] / 7
P = sum(w * (p * Skin[bone]) for bone, w in wtab[r])          # row vectors, translation in row 3
N = sum(w * (n * Skin3x3[bone]) for bone, w in wtab[r])
# per frame
Global[b] = Local[b] * Global[parent[b]]     # Local from quat + translation of the pose
Skin[b]   = InverseBind[b] * Global[b]       # InverseBind = the 4x4 stored at skeleton bone +0x30
```
- Up to **3 bones per vertex** (rows with 1, 2 or 3 entries; most LOD3 rows have 1 or 2). [data]
- Bone indices are **skeleton bone indices through a per-packet palette** (max palette seen 19, max rows 30). [proof]
- Positions are stored once, in **bind-pose model space** (not bone-local). [proof]
- Quaternion to row-vector matrix as in `export.py: qt_mat` (row 0 = `(1-2(yy+zz), 2(xy+zw), 2(xz-yw))`). [proof]
- Bones a clip does not animate keep the skeleton's bind quaternion and translation. [proof] (24-bone clips
  on guests, 21-bone Sniped clip on the rider all look right.)
- `EAGLAnim::Skeleton::PoseGlobalToSkin` and `ActPoser::Skin` exist by name and fit this; I did not read them.

## 3. Skeleton and frames

| model | skeleton | checksum check |
|---|---|---|
| `h_snow*`, `h_snowt*`, `c_bond1`, `c_zoe1` | 2 (riders; 3 has the same checksum) | Model+0xd8 = 0x2dc4 |
| `p_m*` | 0 (male), `p_f*` 1 (female), from the character string | 0x1b27 |
| `a_hand1` | 4 | 0x044a |

- Model space **is** the skeleton's bind space: the bind-pose render with the bones overlaid lines up exactly
  (`h_snow1_bind.png`). Root bone at the origin (pelvis), feet at y = -11, head top at y = +8. [proof]
- Units: rig units = decimetres; world = rig x 0.1 x scale% / 100 (0.1 from the earlier report, [code] there).
- Axes: Y up, character faces +Z, bones named `R...` are at -X. That is a right-handed frame if the names are
  honest. [proof] for the geometry, [inferred] for "right-handed".
- The actor origin is where the clip's root translation puts the pelvis relative to it: about 0 for the
  seated rider clips, (x, 6..10, z) rig units for the chalet Sitting clips (the feet end up near y = 0).

## 4. Proof

Exporter: `models/export.py` (uses `models/model.py` for the model and `models/eagl_fix.py` for the bank).
```
python3 export.py <model.dat> <skel.o> <bank.dat> <clip> <frame> <out_prefix> [--bind] [--bones] [--tex=hhhh:file.rgba ...]
```
It writes `<out>.obj` (v / vt / vn, `usemtl tar_*`) and `<out>.png` with four orthographic views (front, side,
back, top) from a small software rasteriser; magenta marks triangles seen from behind. Textures are dumped
with `models/sshdump` (source `sshdump.cpp`, built against the port's `parse_ssh`) into `models/tex/*.rgba`.
Extracted models are in `models/mdl/`.

Images I looked at (all show an intact human figure, no exploded or collapsed vertices):
- `scratch/models/h_snow1_bind.png`: T-pose with skeleton overlay.
- `scratch/models/h_snow1_idle_tex.png`: `S_SM_D_Idle_Loop` frame 0,
  textured: masked rider in white jacket seated astride, hands forward on the bars. (Bank `sm` has no
  `DefaultPose`; `Idle_Loop` is the seated default.)
- `scratch/models/h_snow1_sniped30_tex.png`: `S_SM_D_Sniped0`
  frame 30: flat on his back, limbs spread.
- `scratch/models/h_snow3_idle_tex.png`: lowest LOD, same pose.
- `scratch/models/p_fjack1_sitting0_tex.png`: `S_SLP_Fem_Sitting0`
  frame 0: woman in a blue jacket sitting with crossed legs, left hand resting on the seat.
- `scratch/models/p_mbord1_sitting1_tex.png`: `S_SLP_Male_Sitting1`
  frame 0: man in red jacket seated low, one arm out, other hand at his chin.
- `scratch/models/c_bond1_idle_tex.png`: Bond in dinner jacket in the
  rider idle pose (no lower legs in the model).
OBJ files with the same names are next to them.

## 5. Conventions for the port

- Units and axes: section 3. Positions come out in rig units; multiply by 0.1 x scale%.
- UV: `s16 / 4096`, v down, wrap mode repeat.
- Topology: triangle strips over `out[]`, strip ends as in the track format.
- **Winding is not usable as stored.** Inside a strip the triangles alternate correctly, but the facing of the
  first triangle differs from strip to strip (about one third of the strips are reversed) and I found nothing
  in the packet that encodes it (not the strip-end bytes, start parity, strip length, or mirror side). Either
  draw characters two-sided with depth test, or orient each strip at load time by comparing the face normal
  with the stored vertex normals (what `export.py` does; it leaves a few back-facing triangles on fingers,
  and 0 to 2 strips per model are genuinely mixed). How the original culls with `SetCullEnable=true` is unknown.
- Lighting: unit normals are there; no vertex colours.
- Matrices: row vectors, translation in row 3, same as the skeleton's stored inverse bind.

### Reuse in the port
Can be reused as is:
- `ElfImage` over `.dat` + `.rel`, relocation lookup (`is_pointer`), symbol table.
- `Decoder::geometry_tag()` (command `04` -> `0x50000000` call -> `0x60` ret tag): exactly this layout.
- The VIF walk skeleton of `Decoder::decode()` (UNPACK size arithmetic, STROW/STMASK skipping), the strip-end
  bytes (`byte / 3`) and `append_triangles()` for strips.
- `nf::parse_ssh` for the textures; `MeshBatch` output.
- "Inherit the previous chain's state" logic of the material scan, extended to palette and weight table.

Must be added:
- Draw-list reader that accepts the `{0xA0000001, 0, n}` record after the list header (or simply take the
  model's list at +0xcc and skip non-`0xA000FFFF` records of 3 words).
- TAR naming: `tar_hhhh_/tar_tttt_/tar_bbbb_` slots instead of `{T0@hash}TEX0::name`; the texture word in the
  `03` command carries a `0x40000000` flag (mask it; the later `06` command has the plain pointer).
- A skinned branch of `decode()`: header `{nout, nv, nbones, nw}` (the vehicle path takes word 0 as the vertex
  count, here it is word 1), V4-16 positions with per-model scale from Model+0x4c, signed V4-16 UV + slots,
  V4-32 normals + blend index, weight table at absolute 0x04, the `0b` palette, output-slot expansion.
- A vertex format with 3 bone indices + 3 weights (or CPU skinning: at most 1766 vertices per rider), a
  per-character matrix palette of up to 34 bones, and two-sided drawing or the load-time winding fix.
- Skeleton reader and the EAGLAnim sampler from the earlier report, with the key-table correction below.

## 6. Correction to the animation report (key tables) [code]

`anim_report.md` 1.4 says a KeyQuat key table has `nkeys` entries including a terminator and that key i sits
at `key_frame[i]`. Reading `FnKeyQuatChan::EvalSQT` 0x275228 and the DeltaChan decoder 0x276820 shows instead:
- the table holds `nkeys - 1` frame numbers; **key 0 is implicit at frame 0**, key j (j >= 1) is at
  `table[j-1]`; the last table entry is `frames - 1`;
- key 0 = the blob's initial values, key j = initial + delta rows 0..j-1, so `nkeys - 1` rows are used (the
  blob stores one spare row).
Example `S_SM_D_Idle_Loop` (19 frames, nkeys 3): table = {10, 18}, keys at 0, 10, 18. `eagl.py` read it as
{10, 18, garbage} and decoded only two of the three keys, so every pose was placed one key late and the last
key was lost. DeltaF3 0x26e4e0 uses the same key search (implicit key 0, `nkeys - 1` table entries, `nkeys`
values); DeltaF1 was not re-read and is assumed identical. `models/eagl_fix.py` is `eagl.py` with this fixed
(three small edits); use it as the reference for the C++ port. Clip lengths and frame counts in the earlier
report are unaffected; "last" root positions quoted there are one key short of the true last key.

## 7. Not determined

- The VU1 microprogram itself: why the blend index is x 7, how lighting and the "shadow" part of
  `BondLitTextureAndShadow_Skin` work, and where the position scale is folded into the uploaded matrices.
- Strip winding / how the original culls (section 5).
- LOD switch distances in world units (the camera factor `k`), and whether field +72 really means "one LOD".
- `a_ssm1` (player sled hands and guns): uses a second render method (`BondLitTextureAndShadowSpecular_Skin`,
  reflection map, `ABM_ADD` state) whose packets `model.py` does not parse. `a_hand1` parses fine.
- The exact meaning of the count words in the draw list with the nested `0xA0000001` record.
- Which hair / eye details exist: there are no separate alpha or eye parts in these files; faces are plain
  opaque texture.
- The DeltaF1 constants block (unchanged from the earlier report) and DeltaF1 key timing (assumed as DeltaF3).
- The head texture variants `h_snowh`, `h_snowt1`, `h_snowth`, `t_snowh` (which character strings use them).
