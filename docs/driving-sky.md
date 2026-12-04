# Alpine Escape (MIS3) sky diagnosis

All paths below are absolute. Scratch work is in `scratch/sky/`
(abbreviated `SKY/` only inside this file's tables). Nothing in the repository was changed.

## Summary

The sky is two camera-centred models. The port assigns each model's geometry packets one packet late, so:

1. the dome loses its whole top (everything above about 40 degrees elevation is a hole showing the fog-grey clear colour, with a saw-tooth edge),
2. the cloud layer loses its outer ring near the horizon,
3. a piece of an exploding barrel is drawn as "sky" around the camera.

The same one-packet shift is what paints the castle curtain walls flat white against the sky at the gate.
Two smaller differences: a palette decoding bug puts black speckle rings in the dome texture, and the cloud
layer does not scroll.

## 1. What the port draws now (verified, screenshots)

| view | file |
|---|---|
| gate, level view (frame 11150) | `SKY/base11150.png` |
| gate, tilted up 25 ticks | `SKY/b_up.png` |
| gate, tilted up 60 ticks | `SKY/base_up2.png` |
| gate, turned left and up | `SKY/b_left.png` |
| garage doorway (frame 600) | `SKY/base600.png` |

- Looking up: a large flat grey area (the clear colour, fog `(40,45,50)`) bounded by a saw-tooth edge; clouds are
  blended over grey instead of over the dark dome. (`b_up.png`, `base_up2.png`, `b_left.png`)
- A dark blue sliver near the top-left of `base_up2.png`: barrel geometry 0.3 m from the eye, textured with the dome texture.
- Level view at the gate: big flat white rectangles left and right of the gatehouse, up to battlement height.
  They are the castle walls with the wrong (snow) material, not sky, but they read as sky/backdrop damage.
- Ray-cast coverage from the dome centre (72 azimuths per elevation, script `SKY/cover.py` on `SKY/verts.txt`):
  dome covered 55/72 at 12 deg, 18/72 at 40 deg, 0/72 from 45 deg upward; cloud layer covered 30/72 at 5 deg.

## 2. What the sky is made of (verified from `snow1a_mis3.crp` / `.ssh`)

Two instances, the first two of the world instance table, both with flag byte +12 = `0x0c` (bit 4 = sky),
both rotated 30 degrees about Y, both placed at (199.9, 10.6, -420.2), both referencing part `{as 0001}`
(`Model[0].01`, which has no geometry of its own; the port falls back to `.00`).

| | `sky01_G` (dome) | `sky02_G` (cloud layer) |
|---|---|---|
| bounds | +-91 m wide, y -21.2..21.2 (a shallow cap, not a hemisphere) | +-70 m, y 4.8..14.9 (flatter cap inside the dome) |
| texture | `sky3` 256x256 PSMT8, 49 colours; radial night gradient, planar-projected (uv = 0.5 + xz/187) | `sky4` 256x256 PSMT8, 244 colours with alpha (PS2 alpha up to 92/128); tiling cloud, uv 0.38..2.09 |
| state | `texalpha=noA;primtype=tristrip` | `texalpha=deepA;primtype=tristrip` (alpha blended) |
| microcode | `MatBondTexturePacked0` | `MatBondScrollTexturePacked0` + `GAME::SimStep` (scrolls) |
| vertex colours | 0x7f grey (1.0); a few darker | mostly (0x4b,0x55,0x5f) = bluish 0.59/0.66/0.74; edge ring 0x7f |
| packets | 7 | 8 |

No moon, star or mountain-backdrop model exists in this track. The `moon` texture in the `.ssh` is 64x64 and
entirely zero, and no TAR binding refers to it.

## 3. How the original draws it (verified from `DRIVING.ELF`, `RSky::Draw(CARP::Instance*, bool)` at 0x1ece18)

- Called first in the world draw (0x21f898), before the rest of the scene.
- `RRenderer::DisableAlphaWrites`, `RFog::DisableFog`, `RLightManager::DisablePositionalLighting(true)`,
  then Z writes masked (0x2913f8 -> 0x28c318 sets ZBUF.ZMSK).
- Loops over consecutive instances while flag bit 4 is set: copies the camera position (x, y and z) into the
  instance translation, keeps the placement rotation, calls `QuickDrawInstance`. Order = instance order: dome, then clouds.
- Restores lighting, Z writes, fog and alpha writes.
- Cloud scroll (microcode in `data\render\bondrm.o` in MISC.VIV, disassembled in `SKY/mc/scroll.txt`):
  after converting UVs to `raw/256 - 128`, it adds `frac(rate * SimStep.x)` to every UV. `rate` is in each
  cloud packet at VU address 244: `(+0.00007, -0.00007)`. `SimStep.x` is the tick counter (0x334000, written at
  0x1d1ef8); the tick rate table at 0x3c1a38 is 60/60/50/60. So 0.0042 texture repeats per second on each axis (one wrap in about 4 minutes).
- The dome microcode takes no light or ambient block: output is texture x vertex colour plus up to four
  positional lights, which `RSky::Draw` turns off.

The port already matches: drawn first, follows the camera on all axes, rotation kept, unfogged, depth cleared afterwards.

## 4. Differences that explain the complaint, ranked

### A. Geometry packets are attributed one packet late (verified, tested) — the main cause
- Evidence: in MIS3 the port reads a primitive's geometry from `chain + 8`. But each primitive's setup stream
  ends with a command pointing at a DMA CALL to the packet stored *before* it (e.g. setup 0x1150 -> 0x1130 -> CALL 0xe30).
  `Decoder::geometry_tag()` already follows this link, but only for MIS4/Paris (`linked_geometry`).
  - packet 0xe28 (labelled `Snowbank_corner_3A`, rock texture) has cloud UVs/colours and spans +-69.5 m at y 4.8..7.1: it is the cloud layer's outer ring;
  - packet 0x3438 (labelled `sky02_G`, cloud state) has dome UVs, colour 0x7f, y up to 21.2: it is the dome top; the port drops it (outside `sky02_G` bounds);
  - packet 0x5528 (labelled `sky01_G`) is 0.6 x 1.0 m with the barrel's vertex colours: it is `explodingbarrel`'s first packet.
- Suggested change: `src/driving/track_model.cpp`, `build_track_scene`.
  - Minimal (sky only): in the `part_mesh` lambda, use the `linked` decoder for the sky articles:
    `const Decoder& decoder = models_with_draw_lists.contains(chains->first) || sky_model ? linked : dec;`
  - Better (whole track): construct `dec` with `linked_geometry = true` for `TrackDrawLists::PrimitiveNames` too, and retire the
    work-arounds that exist because of the shift (the terrain-packet reassignment block, the `floor_packets` table,
    the `CHAL_Door3Ext`, `bomb` and `DrainPipe` borrowings). I only disabled the terrain block in my test; the others need checking one by one.
- Test results (scratch build, env switches `SKYFIX_GEOM=1` / `SKYFIX_ALL=1`):
  - sky only: `SKY/b_up.png` -> `SKY/vG_up.png`; `SKY/base_up2.png` -> `SKY/fix_up2.png`. Hole, saw-tooth and blue sliver gone.
    Coverage after the fix: dome and cloud layer each hit exactly once in every sampled direction (`SKY/verts_fix.txt`).
  - whole track: `SKY/base11150.png` -> `SKY/all11150.png` (white walls become stone, a bare tree and a shed door appear);
    `SKY/base600.png` -> `SKY/all600.png`; `SKY/base6000.png` -> `SKY/all6000.png`. The garage shutter at frame 600 draws differently in this variant; not investigated.

### B. Palette decoding drops colours (verified, tested) — small on the sky, wider elsewhere
- Evidence: `sky3` names 49 palette entries but its palette record stores 56 slots (record length 240 = 16 + 56*4).
  The CLUT is stored in raster order, so entries 41..47 live in slots 49..55. `read_palette` stops at 49, so those
  indices decode to transparent black: 2083 texels (3.2 %) in ring patterns on the dome. `sky4`: 285 texels.
  12 of the track's 91 8-bit textures are affected (`tbgr` 25 %, `tbgb` 11 %, `bn32`, `grsb`, `snw1`, `trs2`, `glas`, ...).
- Suggested change: `src/assets/ssh_texture.cpp`, `read_palette`: read
  `(record length - 16) / entry size` slots (capped at 256) instead of `word4` entries; keep `palette_size = word4`.
  The sentence in `docs/driving-textures.md` saying the rest of the CLUT is unset is wrong for these.
- Test: `SKYFIX_PAL=1`; `SKY/vG_up.png` -> `SKY/vGP_up.png`. On screen the change is slight (up to 9 levels on about 14,000 pixels) because the dome is mostly behind cloud and filtered.

### C. Cloud layer is static (verified in the original, not visible in stills)
- `SceneRenderer::draw_sky` only animates `jcld`/`ocn1` on the island track; the snow call passes no time.
- Suggested change: `src/driving/scene_renderer.cpp`: give `sky4` a motion id,
  add `sample_uv += fract(ticks * 0.00007) * vec2(1.0, -1.0)` (ticks = 60 Hz mission ticks), and pass the mission time
  from the snow branch in `src/app/session_drive.cpp` (line ~1575). A version of this is in the scratch shader; I did not capture a motion comparison.

### D. Sky is tinted by `AmbientSky{World}` (inferred)
- The port multiplies the sky by (0.64, 0.74, 0.84) because the snow branch does not set `u_sky_pass`. The original
  microcode has no ambient input, so the sky should be texture x vertex colour. The same reasoning would apply to
  the unlit world, so treat this as a brightness question for the whole scene rather than a sky-only bug.
- Test: `SKYFIX_PASS=1`; `SKY/vGP_up.png` -> `SKY/vGPS_up.png` (sky about 1.5x brighter and greyer, e.g. (38,51,67) -> (60,69,80)).

## Not determined
- The GS blend equation behind `texalpha=deepA` (the port uses src-alpha / one-minus-src-alpha).
- What `Model[0].01` (the part the sky placements reference) is for.
- Whether a moon is ever drawn: `RSky::Draw` computes a point 1500 m away at `Sunheight` (320) from a light angle but the
  retail code does not use it, and the `moon` texture is blank.
- Why the original masks alpha writes during the sky.
- The reddish sky tint at frame 6000 appears in both builds; it looks like the damage overlay and was not examined.
- No PS2 capture was available, so "matches the original" rests on the binary and data, not on a picture comparison.

## Scratch files
- Variant sources: `scratch/sky/fix/track_model.cpp`, `.../fix/ssh_texture.cpp`, `.../fix/scene_renderer.cpp`
  (changes are marked `EXPERIMENT` or keyed on `SKYFIX_*` environment variables); build with `.../fix/build.sh`; binary `.../fix/nightfire_sky`;
  screenshot helper `.../shot.sh`.
- Dump tools: `.../skydump.cpp` (sky batches), `.../tm_debug.cpp` (run with `SKYDBG=1`: sky articles, packets, states), `.../vif.cpp` + `.../vifdec.py` (VIF packets),
  `.../vu.py` (VU1 disassembly), `.../devsym.py` (dev symbol table).
