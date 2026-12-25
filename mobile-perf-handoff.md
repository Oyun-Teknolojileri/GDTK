# Mobile performance scan: handoff notes

State of 2026-12-25. The slowdown on the second phone is found and taken out, see "Solved". Both phones are at least as
fast as before in every scene measured.

## Goal

A faster frame at the same picture, within OpenGL ES 3.0 and WebGL 2.

## Newest state

Frame in ms, landscape. "Ring removed" is d16ec2d, the table further below starts there as well.

| Scene | CL7 846ff00 | CL7 ring removed | CL7 now | S8 846ff00 | S8 ring removed | S8 now |
|---|---|---|---|---|---|---|
| Insomnia city | 38.4 | 32.5 | 29.4 | 44.9 | 42.4 | 33.7 |
| Insomnia small-scene | 31.0 | 28.1 | 26.2 | 33.7 | 27.0 | 25.7 |
| Insomnia reflective | 230.0 | 222.9 | 170.4 | 139.4 | 134.7 | 126.5 |

| Step | City CL7 | City S8 |
|---|---|---|
| Draw list: one upload of the per draw blocks a pass | 32.5 -> 32.5 | 42.4 -> 37.5 |
| Shadow atlas and bloom store only what is read | 32.5 -> 31.3 | 37.5 -> 37.5 |
| Colors of the forward shader in half precision | 31.7 -> 30.9 | 37.6 -> 36.0 |
| Welded vertices in the depth passes, 16 bit indices | 30.9 -> 30.2 | 35.9 -> 33.6 |
| Shadow jitter without sine and cosine | 30.2 -> 29.4 | none |

SSR, whole frame of reflective: march and refinement in two loops with a branch free average 221.6 -> 178.6 on the CL7 and
134.6 -> 128.2 on the S8, a quarter size depth for the steps 178.4 -> 170.4 and 128.5 -> 126.5. Left in it: march and
refinement about 60 / 34 ms, the taps of the resolve about 32 / 16 ms.

Tried, no gain on either phone, not in the branch: triangles ordered for the vertex cache in the depth passes, a program
variant without the tangent frame for materials without a normal map, normal mapping in half precision, a shorter
specular antialiasing.

The shadow jitter is spread over a square instead of a disc, without sine and cosine. On Lucy's map the faint dots on
surfaces at a grazing angle to the light become diagonal streaks with it. The dots are there with the old jitter too; they
are put down to the light's BleedingReduction, 0.55 in Lucy.scene against a default of 0.1, which multiplies every wrong
bit of shadow by 2.2. The jitter stays, the setting of the light is what to change.

Two traps of the S8. A service of the phone clears the upper GPU clock lock now and then; the lock has to be renewed during
the run and the clock read along with it (`/sys/class/misc/mali0/device/clock`), a run at another clock is void. And two
installs of the same code can differ by 0.2 ms, so a smaller difference needs a control build.

Lucy starts and draws on both phones, its frame rate was not measured again. Not run after these steps: Vulkan, web,
desktop. The changed C++ files were type checked for Windows, Vulkan backend included.

## Solved: Lucy was extremely slow on a TECNO CL7

Phone: TECNO CL7, Android 16, MediaTek MT6855, PowerVR BXM-8-256. Lucy ran at 2.9 FPS there.

The cause was the per draw ring: `glMapBufferRange` with the unsynchronized bit, once for every draw, into a buffer the
frame already uses. The Mali-G71 driver takes that well, the PowerVR driver spends the time of the frame on it. One app
with a switch, small-scene, landscape, ms:

| Upload of the per draw block | CL7 frame | CL7 render cpu | S8 frame | S8 render cpu |
|---|---|---|---|---|
| Ring of 4 MB buffers, a map per draw (removed) | 66.6 | 65.9 | 27.2 | 22.3 |
| Ring of 64 KB buffers, a map per draw | 68.9 | 68.3 | 27.2 | 22.2 |
| `glBufferSubData` into the pool (now, as before the branch) | 28.1 | 7.3 | 27.0 | 21.7 |
| Unsynchronized map of the pool's buffers | 28.1 | 7.1 | 27.0 | 21.8 |
| Persistent ring, `GL_EXT_buffer_storage` | 28.0 | 6.4 | 27.3 | 22.2 |

The same in the city, two runs each:

| Upload | CL7 frame | CL7 render cpu | S8 frame | S8 render cpu |
|---|---|---|---|---|
| `glBufferSubData` into the pool (now) | 32.6 | 12.9 | 42.4 | 37.3 |
| Unsynchronized map of the pool's buffers | 32.6 | 13.1 | 40.7 | 35.5 |
| Persistent ring, `GL_EXT_buffer_storage` | 32.6 | 10.8 | 37.6 | 27.3 |

The persistent ring is the best on both, but it needs an extension and so a second path for devices without it.

## The branch without the ring, against 846ff00

| Scene | CL7 before | CL7 after | S8 before | S8 after |
|---|---|---|---|---|
| Insomnia city | 38.4 ms | 32.6 ms | 44.9 ms | 42.4 ms |
| Insomnia small-scene | 31.0 ms | 28.1 ms | 33.7 ms | 27.0 ms |
| Insomnia reflective (one run) | 230.0 ms | 222.9 ms | 139.4 ms | 134.7 ms |
| Lucy, map Lucy | 15.3 FPS | 15.2 FPS | 65.6 ms | 60.8 ms |
| Lucy, map Battle | 27.1 FPS | 27.6 FPS | 46.6 ms | 45.0 ms |

Lucy's own map gains nothing on the CL7. What limits it there is not known. The Lucy numbers are from builds without
vsync and with a finger resting on the screen: the CL7 lowers its clocks when nobody touches it, which hides differences.
The clocks of the S8 were pinned, those of the CL7 can not be.

**Measure every change of the driver facing code on both phones.**

## What the branch changes

| Change | Where |
|---|---|
| `LocalVolumes` define leaves the reflection volume code out of draws no volume reaches | `ibl.shader`, `ForwardPass` |
| No full screen copy of the frame where the driver resolves MSAA itself | `ForwardSceneRenderPath`, `Renderer`, `GLBackend` |
| Bloom's sum is added in the composite when FXAA, UI, SSR and DoF are off | `BloomPass`, `GammaTonemapFxaaPass`, `GameRenderer` |
| SSR resolve partly at 16 bit, depth and normal reads of the trace at level 0 | `ssrResolveFrag`, `ssrFrag`, `normalEncodingInc` |
| Parent lookup of the scene loader through a map instead of a search per entity | `Scene::DeSerializeImpV045` |

Shaders and library belong together, a game has to be packed again.

## Measurements on the reference phone, 2026-12-23

The column "Branch" still has the ring in it, which is gone now.

Galaxy S8 (SM-G950F, Mali-G71, Android 9), clocks pinned: GPU 385 MHz, big cores 1703 MHz. Insomnia test project, release
build, landscape 2220x1080 drawn at 1887x918, MSAA 2x. Period of a frame in ms, base is 846ff00.

| Scene | Base | Branch | Change |
|---|---|---|---|
| city (unity-city) | 44.9 | 37.7 | -16 % |
| small-scene | 33.6 | 27.1 | -19 % |
| reflective, SSR on | 140.0 | 134.3 | -4 % |

City, from loading the scene to the first performance line: 24 s before, 7.5 s after.

Portrait hides the cost of the city: 34.5 ms base and 31.7 ms with the branch at that point, against 44.9 and 42.2 in
landscape. Measure in landscape.

Ways to upload the per draw block, city, landscape:

| Way | Period | CPU of the render |
|---|---|---|
| `glBufferSubData` into a pool, DYNAMIC (as before) | 41.6 | 36.5 |
| The same, STATIC / STREAM | 41.0 / 40.8 | 36.0 / 35.8 |
| Unsynchronized map of the pool's buffers | 40.9 | 35.7 |
| Ring of 1 MB buffers, unsynchronized map | 39.2 to 39.4 | 34.1 to 34.3 |
| Ring of 4 MB buffers, unsynchronized map (removed) | 37.7 | 29.4 |
| Ring, `glBufferSubData` | no frame rate line within 11 s | |

Smaller findings, portrait: the reflection volume code cost 1.5 ms in small-scene without any volume in reach (forward
shader 46.7 to 28.0 arithmetic cycles in malioc); level 0 reads in the SSR trace saved about 2 ms of 151.

Picture, base against branch with SSAO off (its kernel is random at every start): small-scene 61 dB PSNR or more with the
defaults, FXAA on, MSAA off and bloom off; city 60.4 dB. Reflective is noisy: 44.7 dB between base and branch, 34.9 dB
between two runs of the base.

Not run: Vulkan, web, desktop. The changed C++ files were only syntax checked for web and Windows.

## Ideas left

- City is limited by the pixels on both phones now. The shadow lookup and MSAA are the largest single costs.
- `Scene::GetFirstByName` walks all entities. Insomnia's `Game.cpp` calls it every frame, about 8 % of the main thread.
- SSR is still about 100 ms of the reflective scene. The previous normal and depth buffer is copied, swapping the two
  targets would save that.
- `Renderer::CopyTexture` seems to leave its source on nearest filtering, which would affect the upscale with SSR on. Not
  checked.
- A headless `ProbeBake --lm-apply` drops parameters only the editor knows when it saves the scene.
