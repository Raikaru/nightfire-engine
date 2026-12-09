# Particle texture requests

Please generate the ten images below, one image per numbered item, and save each as a PNG into
this folder (`engine/art-in/`) under the file name given. Do not edit any other file in the
repository.

## Rules for every image

- Square 1024x1024 PNG.
- Game particle texture for a 2002-era first-person shooter remaster: semi-realistic, slightly
  stylised.
- No text, no borders, no watermark, no ground or scene.
- Lit evenly from the front with no cast shadows.
- Four variations arranged in a clean 2x2 grid, each one centred in its quarter with clear empty
  margin around it and nothing crossing between quarters.
- Background exactly as the item says. Where it says transparent, the PNG must have a real alpha
  channel (no checkerboard pattern, no white fill). If real transparency is not possible, use a
  flat pure green (#00FF00) background instead and add `-green` to the file name.

## Glowing effects: pure black background (#000000)

### 1. `sparks.png`

Four bursts of hot metal sparks from a bullet striking steel: thin bright streaks fanning outward
from a centre point, white-hot at the core fading to orange at the tips, a few tiny detached
glowing dots. No smoke.

### 2. `impact-flash.png`

Four small bullet-impact flashes: a soft irregular star-shaped burst of white-yellow light with a
few short uneven rays, fading smoothly to black at the edges.

### 3. `dust-puff.png`

Four soft puffs of dust in plain white and light grey only, wispy and uneven at the edges, denser
in the middle, fading smoothly to black. Greyscale only so it can be tinted.

## Solid pieces: transparent background

### 4. `wood-splinters.png`

Four small clusters of pale wood splinters and chips, as if blown out of a plank: long thin shards
with torn fibrous ends, a few tiny fragments. Raw light wood colour.

### 5. `stone-chips.png`

Four small clusters of grey concrete and stone chips: angular broken fragments of different sizes
with rough faces and a little fine grit. Neutral mid-grey.

### 6. `glass-shards.png`

Four small clusters of broken glass shards: sharp angular pieces, mostly clear with pale
blue-green edges and bright white edge highlights.

## Bullet marks: transparent background, viewed straight on

### 7. `mark-metal.png`

Four bullet marks on steel: a small dark dented crater with a bright scraped bare-metal ring
around it and faint dark scorch fading outward. Only the mark itself, no surrounding metal plate.

### 8. `mark-wood.png`

Four bullet holes in wood: a small dark hole with pale torn splintered fibres around the rim. Only
the hole and its splintered rim, no surrounding plank.

### 9. `mark-stone.png`

Four bullet marks in concrete: a shallow pale chipped crater with a darker centre and a few short
hairline cracks. Only the mark, no surrounding wall.

### 10. `mark-glass.png`

Four bullet holes in glass: a small hole with white radiating cracks and a ring of fine concentric
fractures. Only the white cracks, nothing behind them.

## Priority

If doing fewer than ten, do 1, 3, 4, 5, 7, 8 and 9 first. Snow and dirt reuse the dust puff with a
tint.
