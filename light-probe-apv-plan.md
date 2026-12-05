# Light probes: the sparse brick pool

> Working plan for the probe path of the baked diffuse GI. Target branch: `feature/probe-brick-pool`,
> started from `develop` at `1e2ea11`. The dense `.pgi` probe path is retired; the brick pool is the
> only probe path in the engine. The old `feature/light-probe-apv` attempt is not merged and not used
> as a reference.

---

## 0. Where the work stands

| Piece | State | Proof |
|---|---|---|
| 3D texture target (`Target3D`, `TextureSettings::Depth`, GL and Vulkan) | done | builds; probe pool capture |
| `DataTexture` 3D upload and `sampler3D` / `viewType = "3d"` | done | RenderDoc shows `ProbePool` 10x10x10 and `ProbeIndirection` |
| `.pbs` brick pool format (bordered slab, indirection, packed alpha) | done | `--selftest` round trip |
| L1 in a second texture (RGBA8, three slabs per brick, `.pbs` version 3) | done | `--selftest` L1; Lucy pillars |
| Sparse slot allocation (untraced brick gets no slot unless geometry dropped a probe in it) | done | `--selftest` empty brick, blocked brick |
| Manual eight tap sampling with coverage renormalisation | done | `--selftest` tap addressing / eight taps |
| Geometric normal side test | done | `--selftest` normal test; acceptance sample below |
| Wall positions (three 5 bit fields, packed in alpha) | done | `--selftest` packing / snap; `--inspect` on Lucy |
| Fallback to nearby covered probes before the sky | done | `--sample` on probeladder; editor |
| Bake packs the pool brick by brick | done | `ProbeBake` writes `probeladder.pbs` |
| Editor load/upload/visualise through the pool | done | editor renders and the pool is bound |
| `.pgi` reader/writer and the dense upload | removed | `ProbeVolume.h` keeps only the bake's dense grid |
| `--selftest` coverage of the new pieces | done | `ProbeBake.exe --selftest` all pass |
| Vulkan runtime path | written, not exercised | this tree is configured with `TK_VULKAN=OFF` |
| Varying density: where finer levels are needed (`ProbeRefine.h`, analysis only) | done | `--refine 3 --refine-reference` on battle-min |
| Varying density: levels in the pool (`.pbs` version 4), two level indirection, shader and CPU mirror | done | `--selftest` levels; battle-min written pool grades as the analysis (1.65 vs 1.64 percent) |
| Varying density: seams between levels, editor walkthrough | open | section 9 |

---

## 1. Why a brick pool

The dense path paid 32 bytes per probe: four `RGBA16F` array layers (three colour channels plus a
coverage layer) for an L1 grid, and the texture was dense even where the bake had nothing worth
sampling. The pool pays 8 bytes per texel over a bordered 10x10x10 slab per brick, which is about
15.6 bytes per probe, and a brick with no traced probe pays nothing at all. That is at least a 2x
saving on any volume and around 4x where the geometry is sparse, which is the case the open-world
path needs.

The fetch changed shape with it. A hardware trilinear fetch reads eight texels with one filtered
`texture()` call; the pool reads eight texels with `texelFetch` plus one indirection fetch and does
the weights by hand. The instruction count is comparable, the bandwidth is lower, and - the reason
the manual path exists - the weight can carry the coverage, the normal side test and the visibility
mask, none of which a hardware filter can see.

## 2. The brick and the slab

- A **brick** is 8x8x8 probes. The bake rounds its probe grid up to a whole number of bricks per
  axis, so a brick is always full and the volume box maps exactly onto the grid.
- The pool stores a brick as a **10x10x10 bordered slab**. The border holds the neighbouring brick's
  real edge probe; at the volume boundary it holds the brick's own edge probe (clamped). The
  eight taps of a trilinear sample therefore never leave one slab.
- The **indirection** is one `R32F` texel per brick cell, slot zero meaning "no brick". A slot is
  not packed into a half float: above 2048 an `R16F` rounds the integer to the nearest even number,
  the shader reads the neighbouring brick, and the artefact is a checkerboard exactly one brick wide.
- The slab chosen for a sample is the one that owns the probe nearest the sample point, so a two tap
  block that straddles a brick face reads the far tap from the near slab's border.

## 3. Sparseness

A brick earns a slot only when at least one of its probes was **traced**. A brick whose probes were
all filled from a neighbour is not stored: its values still reach the neighbouring slabs through
their borders, so dropping it opens no seam, but the brick itself costs no VRAM. The shader reads a
zero indirection entry and falls back to the sky there.

Coverage and sparsity are different questions and are encoded separately:

- **Sparsity** is decided from `ProbeVolumeData::valid` (what the bake actually traced).
- **Coverage** is decided from `ProbeVolumeData::blocked` (what carries a value). A filled probe is
  covered, because it holds a usable copy; a walled-off probe is not, because reading it as black
  would darken the cell.

This is what lets a sealed room read as absent rather than black while an open-air brick still
disappears from VRAM.

## 4. The `.pbs` format

Little endian POD, magic `PBS1`:

```
magic[4], version, brickProbes, slabSize
probeGrid.x/y/z, brickGrid.x/y/z
poolGrid.x/y/z
transform[16], boxMin[3], boxMax[3]
uint64 brickCount, uint32 indirection[brickCount]
uint64 poolTexelCount, uint16 pool[poolTexelCount * 4]
l1Grid.x/y/z, uint8 l1[l1Grid * SlabSize^3 * 4]                      (version 3)
levelSplit (3), levelCount, uint64 n, uint32 refinedOf[n],           (version 4)
uint64 m, uint32 refinedTable[m]
```

Levels (version 4, version 3 files load as pools without levels). A finer brick is an ordinary
bordered slab in the same pool, a third of the spacing of the level above (`LevelSplit`), at most
`MaxLevels` (3) deep. The table that finds it is two levels deep: `refinedOf[b]` is 0 for a base
brick read as it is, else `offset * 4 + depth`; the sub table at `offset` is a header (the base
brick's own entry, `(slot + 1) * 4`) followed by `n^3` entries, `n = 3^depth`, each
`(slot + 1) * 4 + level` for the finest brick covering that cell of the base brick. On the GPU
(`PackProbeIndirection`) the base entries and the sub tables are one linear R32F array laid into a
cube rounded 3D texture; a refined base entry becomes `(brickCount + offset) * 4 + depth`, the
texture index of its header. A lookup is at most two dependent fetches, and the table only grows
where the volume is refined (a flat table at 0.1 m would be 27^3 entries per 2.7 m base brick).
After the fetch, the lookup runs the same code on the level's lattice; a brick reached through the
corner fallback is read at its own level.

`poolGrid` is the cube rounded packing of the slotted brick count
(`PackProbeBrickPoolGrid`), so the pool texture is `poolGrid * SlabSize` on each axis. The file is
read through `FileManager::ReadFileBuffer` when the engine is up, so it travels inside the resource
pak.

A pool texel is `RGBA16F`:

- **rgb**: the DC spherical harmonic of the probe, already convolved with the clamped cosine and
  divided by pi - the same quantity the dense path stored in its first coefficient.
- **a**: a bit pattern, not a quantity. Three wall fields, one per +axis neighbour: 0 when nothing
  stands between the probe and that neighbour on the lattice line, else 1..30 for the slice of the
  cell the first surface is in. The 31^3 combinations are numbered `x + 31 y + 961 z` and written as
  a normal FP16 pattern (exponent `1 + n / 1024`, mantissa `n % 1024`); the sign is the coverage,
  positive for a probe that carries a value. Never a denormal, infinity or NaN, so `texelFetch`
  returns the exact bits and `packHalf2x16` recovers them, with no extra texture, sampler or layer.
  Zero is an empty texel. Pool version 2; version 1 files are refused and need a re-bake.

## 5. Sampling (`probeGI.shader`)

For a world point and geometric normal:

1. Transform to volume local space, compute `uvw`, the edge fade in cells, and the probe-space
   coordinate `q`. Outside the box the weight is zero and the sky keeps the pixel.
2. Choose the slab of the nearest probe, fetch the indirection slot. When that brick is empty, try
   the bricks of the cell's other corners: the cell may straddle a face into a slotted brick, and any
   corner's slab reaches the other seven corners through its border. Only when no corner has a slot
   is there no brick: return the sky and set the weight to zero with it.
3. Fetch the eight taps with `texelFetch`, addressed relative to the slab origin plus the border.
4. Pick the pair the surface reads on each axis from the side the normal points to.
5. Leak fix (always on):
   - A tap whose probe sits behind the offset-less surface point gets weight zero:
     `side = dot(probeLocal - surfaceLocal, nLocal)`, ramped with
     `smoothstep(0, 0.25 * cell, side)`.
   - For each axis whose pair is walled, snap the fraction to one side so no weight crosses the
     wall, covered or not. The wall is read from the lower probes of the cell's pairs along the axis:
     the column in front of the face on an axis the normal separates (|n| >= `ProbeFaceAxisMin`),
     every column the pixel blends on an axis the surface runs along (walled if they carry at least
     half its weight), and the farthest of their walls is the one compared. When the geometric
     normal separates the two probes, the face is the wall: snap to the one in front of it; where
     the face's plane carried to the probes puts both on one side (a ridge), snap to the one the
     normal points to. Snapping
     by the fraction alone sent a negative-facing face onto the relocated probe behind it; the side
     test then dropped every tap and the cell went dark. When both probes are in front (a floor next
     to a perpendicular wall, a wall above a floor), snap to the probe on the pixel's own side of the
     wall: the pixel's fraction of the cell, nudged `ProbeWallBias` (0.05 cells) along its normal,
     against the wall's. A six bit "blocked" mask could only split the cell at its middle there, and
     the strip between the wall and the middle read the far side - the band along a wall's foot.
     The walls are cast along the lattice lines (that is what the fraction is measured on). Reading
     one column, picked by the normal's sign, stepped the light outside across a sloped gable in
     whole cells; averaging the columns placed a wall nowhere where they hit different surfaces.
     Selftests 13e (slope) and 13f (ridge) cover both.
6. Weight each tap by `trilinear * coverage * normalWeight` and divide by the sum. The
   renormalisation is what makes an uncovered tap behave as an absent probe instead of a black one.
   Only an exactly empty sum counts as nothing left: an absolute cut (it was `1e-3`) threw away real
   but small weights - a floor just under a probe plane gives its front probes a side taper near
   zero - and handed curved patches of an indoor floor to the sky.
   When the sum is empty, the cell has a brick and the sky is the wrong answer, so two fallbacks run
   before it:
   - the covered taps of the cell, with the fraction from before any snap and a `1e-4` floor on the
     trilinear term, a tap in front of the surface weighted 1000 times one behind it;
   - when no corner of the cell is covered (under a car body, on a hood: every probe in or against
     the mesh and left untraced), the covered probes of the 4x4x4 ring around the cell, weighted by
     inverse squared distance in cells with the same front preference. Only what the slab holds is
     read; the part of the ring past the slab border, across a brick face, is skipped.
   Both fallbacks keep to the side of a face that is itself the wall: on an axis whose snap the
   normal decided (it separates the pair) and that the normal crosses at `ProbeFaceAxisMin` (0.5)
   or more, no probe behind the face is read. Without that, a room's inner wall beside a window
   read the outside: the probes just inside the thick wall were too close to it to carry a value,
   the snap rightly emptied the sum, and the cell fallback then took the covered probes across the
   wall - a flat bright patch, measured with `ProbeBake --pick` on `unity-battle-royale`. Snaps by
   wall position are not kept for the fallbacks, and neither is a face axis the normal only grazes:
   a wall face tilted a few degrees, or a lattice line running along it, otherwise left the fallback
   nothing to read and handed the pixel to the sky.
   Only when the ring has no covered probe either does the sky keep the pixel, and the weight goes
   to zero with it.
7. Evaluate the DC term (`0.282095 * rgb`) and scale by the volume intensity.

`NormalOffset` was removed: it was only read on the pre-fix path, and the two fixes do not
compose - the shift moved the whole cell while the side test drops individual probes behind the
surface. A parameter that reaches the GPU as `probeRes.w` and is never read on the shipped path is
worse than no parameter.

The `PROBE_LEAK_FIX` define and the matching `ProbeBrickSampleParams` knobs of the CPU mirror were
removed: the side test and the mask snap are the only path, so there is no pre-fix lookup left to
A/B against.

## 6. Bake

`TraceBakeScene` keeps the existing CPU path tracer, validity/relocation, denoise and fill. It now:

- rounds the requested probe grid up to whole bricks,
- builds the six bit neighbour visibility once (`BuildNeighbourVisibility`, one ray per probe per
  axis, boundary bits set because there is no geometry outside the box),
- fills the untraced probes and marks the blocked ones,
- packs the dense grid into `ProbeBrickPool` (`BuildProbeBrickPool`), writing the slab borders from
  the dense grid even when the neighbour brick has no slot.

The bake result carries both the dense grid (bake-side only) and the pool. Only the pool is written
and uploaded. The editor applies a finished bake through `ApplyBakeFile`: it writes the path with the
`BakeFile` callback's path guard suppressed, loads the file and uploads the pool immediately. The
guard is there so an entity mirroring its parameters does not re-read a multi million probe bake on
every slider tick; a re-bake writes a new file at the same path, and letting the guard see it left
the previous pool on screen until the scene was reopened.

## 7. Verification

### 7.1 Build and selftest

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File BuildScripts\build_fast.ps1 -Config Release
BinRelease\ProbeBake.exe --selftest
```

`--selftest` covers, besides the existing sky/SH checks:

- alpha packing: every combination of the three wall fields survives the FP16 round trip with its
  coverage as a normal number, a zero texel reads uncovered and open, the field boundaries
- empty brick counting and slot allocation, and the sky fallback when nothing is covered (empty
  brick, or a brick whose probes are all uncovered)
- manual tap addressing inside a brick and across a brick face through the slab border
- coverage renormalisation, including a four tap weighted mean with one uncovered tap (the other
  four taps of the cell sit behind the surface)
- the normal side test
- the wall snap (a pixel on a floor takes the side of the wall it is on: wall at 0.3 and 0.7 of
  the cell around a pixel at 0.5), the face rule (a face whose normal separates the pair takes the
  probe in front, whatever the wall says), the negative normal, and the visible-side pair (a wall on
  the base corner's line must not snap a surface that samples the line above)
- surface contact: a lattice point on a box's face, or a hair inside it, is relocated to the face's
  open side and kept; one a quarter cell inside is still dropped as buried
- the fallback keeping its side (a face just inside a wall whose own probes are empty reads the
  ring one step further in, not the covered taps behind the wall)
- `.pbs` round trip of the indirection and the pool bytes

### 7.2 Scene bake and sample

```powershell
$res = C:\Users\Cihan\Documents\TKMyWorkSpace\MultiverseGo\Resources
BinRelease\ProbeBake.exe --root $res --scene Scenes\probeladder.scene `
  --out LightProbes\brickpool_test.pbs
```

`--out` resolves relative to `--root`, the same way the component's `BakeFile` does. A `--sample
x,y,z,nx,ny,nz` option loads the written `.pbs` back and prints the value and the volume weight
from the CPU mirror, which is how the acceptance can be checked headless:

```
# The dark side of the 5 cm divider in probeladder, at 0.4 m spacing (box 3.2 m, 8^3 probes).
--sample 0.83,2.775,-9.2,1,0,0
  0.0000 0.0000 0.0000 (weight 1.000)
# The lit side of the same divider.
--sample 0.77,2.775,-9.2,-1,0,0
  0.3122 0.2855 0.4490 (weight 1.000)
```

The dark face stays dark and the lit face does not average in the dark side: the light stays on the
side the surface belongs to. The weight of 1 on the dark face matters as much as its value: it says
the pixel reads the volume, not the sky.

### 7.3 Editor

Open the editor and check `BinRelease\Log.txt` and the console for `Shader compile failed`. The
editor run through RenderDoc reports the two pool textures as resources of the frame
(`ProbePool` 10x10x10 `R16G16B16A16_FLOAT`, `ProbeIndirection` 1x1x1 `R32_FLOAT`) and the forward
pixel stage samples both. Note: on this machine a RenderDoc capture currently crashes the editor
about a second after the capture is written (a dump lands in `%LOCALAPPDATA%\CrashDumps`); a normal
editor run is stable, so the capture itself is usable.

Older `.pbs` files in a project are refused by the version check and must be re-baked. The
`probeladder.scene` used for the checks was re-baked with `LightProbes/probeladder.pbs`.

---

## 8. Things that cost time and are worth not rediscovering

1. **GLSL `clamp` does not take a mixed scalar/vector bound set.** `clamp(vec3, 0.0, vec3)` fails to
   compile; the min side has to be `vec3(0.0)`. One missing conversion took every PBR material to
   black, because the whole forward program failed to link.
2. **`TextureSettings` is initialized positionally in several places.** Inserting `Depth` after
   `Layers` shifted every trailing `GenerateMipMap` flag by one field. The default `Texture` settings
   and the prefiltered cubemap both had to gain an explicit `0` for the new field; missing that
   silently disabled mipmap generation.
3. **The bake tool's relative `--out` used to resolve against the process working directory.** The
   scene names its bake relative to `Resources`, so the file written next to the executable was never
   the one the scene loaded. It now resolves against `--root` and prints the absolute path.
4. **An old file of the same name is worse than no file.** The version check refuses it, the
   component logs the failure, and the volume contributes nothing; the scene then looks like the
   feature was never built. Re-bake before opening.
5. **A 3D texture's side is not the 2D limit.** The device reports the 2D maximum; GL ES 3.0 only
   guarantees 2048 for 3D. The pool sides are small (a 32 brick cube is 320 texels), so the capacity
   presets stay useful, but do not assume the 2D number applies.
6. **The pool must be uploaded before the indirection.** A table uploaded first can point a frame at
   slab texels that do not exist yet.
7. **A solid is not a wall, and a relocated probe's mask is not a wall either.** The relocation
   budget (`maxRelocation` cells with `maxRelocationWorld` as a floor) is bounded on purpose, so a
   probe deep inside a one metre pillar stays where it is and the pool writes it uncovered. Probes
   near a face do get pushed out, but their visibility mask was cast from the buried lattice
   position where every ray hits the solid. Reading that mask snapped the solid's own face onto
   empty texels: Lucy's dummies showed hard rectangular patches on their top faces at 0.5 m spacing.
   The shader reads the mask from the normal-side probe instead, which is outside the solid and
   sees no geometry above it.

## 9. Open work

- Vulkan was not exercised in this tree (`TK_VULKAN=OFF`); the code paths are written but need a
  device run.
- The directional L1 terms travel in a second texture since version 3 (`ProbeBrickPool::l1`): per
  channel, the L1 vector over the DC term over `ProbeL1RatioMax`, as `128 + 127 s` in RGBA8, three
  slabs per brick. Evaluated as `DC * (1 + 2 s.n)`; 20 bytes per texel in all, 2.5x the DC only pool.
  One sampler, at slot 16: units 0-15 are all taken by the default program (2 and 3 by skinning),
  and a GL ES 3.0 fragment shader is bounded in sampler count, not in unit number.
- The 0.4 m spacing acceptance was checked through the CPU mirror and the bake; the visual
  acceptance in the editor is still to be walked through on the scene at that spacing.
- The `feature/light-probe-apv` ladder (levels, budget, streaming) is not part of this slice and was
  not merged. If it returns, it has to be rebuilt on top of this pool, not beside it.
- Varying density. `LightProbeBake::AnalyzeProbeRefinement` (`ProbeRefine.h`) decides where finer
  levels go and, with `ProbeRefineParams::output`, writes them into the pool (`AddProbeBrickLevels`),
  each slab copied from the trace that verified it. `ProbeBake --refine 3` and the volume's
  `RefineLevels` setting bake them. Default: three
  levels of thirds (2.7 / 0.9 / 0.3 / 0.1 m). Each level samples the visible faces of each child
  brick, traces the candidates at the finer spacing (128 paths, which picks the same bricks as 512)
  and keeps a child where 0.25 m2 or 20 percent of its faces read differently (more than 0.08 and
  1.8x in mean irradiance), or where the coarser level has no probe at all. Each wrong point weighs
  its contrast in steps of 1.8x, from 1 to `maxErrorWeight` (4): a narrow corner leaking light ten
  times too bright otherwise never reached 0.25 m2. On six author-marked leaks in `battle-min` the
  weight cleared the three corners the 0.3 m level reads right (2.77 -> 1.62 percent wrong over a
  14 x 9 x 14 m region, 6.8 -> 10.9 MB); an unweighted 0.12 m2 threshold clears the same three at
  1.73 percent / 9.9 MB but leaves more of the high contrast error. The other three are faces a few
  centimetres wide (a beam edge, the side of a slab on the floor) that only the 0.1 m level reads
  right, too small an area for any brick sized threshold. Graded against a 0.075 m
  bake of `battle-min.scene` (`--refine-reference`, region 16 x 14 x 16 m): 1.6 percent of the faces
  read wrong at 6.8 MB, against 9 percent for a fixed 0.6 m lattice at 3.5 MB. The rest is mostly
  10-15 cm gaps (a beam under a ceiling) the 0.1 m level reads right but the keep rule finds too
  small. Next: seams (a fine brick's outer layer taken from the coarse interpolation where the
  two agree) and the editor walkthrough. Streaming later; the base brick is the natural unit, since
  its sub table and slabs travel together.
  Diagnostics: `--refine-report` (kept bricks), `--refine-wrong` (wrong points), `--place x,y,z,cell`
  (the bake's placement verdict for one lattice position), `--inspect <pbs> --list-levels <file>`
  (every level brick and its uncovered probes), `--where <name>` (world bounds of entities),
  `--refine-verified <file>` (every verified child with its wrong and occluded counts, kept or
  not), `--refine-probe x,y,z,r` (prints every verified point near a position, both reads),
  `--refine-weight <w>` (maxErrorWeight; 1 is unweighted), `--refine-concurrent <n>`.
  Bake time: a level's regions are verified four at a time (`concurrentVerifies`) and merged in
  region order, and the trace's neighbour visibility and fill rays run on the bulk pool; battle-min
  with three levels went from 145 to 62 s (CPU use 22 -> 45 percent of 32 threads), the same file
  byte for byte. Levels stay sequential: a level's regions come from the bricks the level above kept.
  Editor: the bake reports each step (lattice, then scan and trace per level, then the write) with
  its own progress, VisualiseProbe draws the level bricks on their own lattices (blue in the status
  view). The shader, the probe display and the render job assignment read the grid in the box the
  bake was traced in (`GetBakedBox`, `GetSampledBoundingBox`), not through Size / PositionOffset:
  those describe the next bake and drift from the file (a box fitted or edited after the bake, a
  bake that grew Size and was cancelled, a scene left unsaved), and mapping through them squeezed
  the grid and slid every probe and its light toward the box centre.
