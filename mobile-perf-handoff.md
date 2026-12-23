# Mobile performance scan: handoff notes

State of 2026-12-23. **Work in progress, do not merge.** Faster on the reference phone, but the first run on a second
phone was very slow and the reason is not known yet. Start with "Open problem".

## Goal

A faster frame at the same picture, within OpenGL ES 3.0 and WebGL 2.

## Open problem: Lucy is extremely slow on a TECNO CL7

- Phone: TECNO CL7, Android 16, MediaTek (`ro.hardware.egl` is `mtk`), arm64. The GPU model was not read.
- Lucy, map Lucy, release build of this branch: the overlay showed **2.4 FPS, 414.12 ms**, 2436x1080 drawn at 1218x540,
  314 draw calls, 0 instanced, MSAA 2x, SSAO, bloom, 2 cascades, shadow map 1K, occlusion culling on.
- That is one reading, seconds after the start and right after shaders were compiled. The user then played it, Battle
  included, and reports it as extremely slow, so it is not only the start.
- About 40 s after the start the game's main thread used about 54 % of a core and the GL render thread 14 %. The main
  thread is not saturated, which points at waiting for the GPU or the driver. Not proven.
- Thermal status was 0. The log had no errors, the game did not crash.
- A measurement through SurfaceFlinger was stopped before it gave a number. Nothing below was ever measured there.

What changed at once in that build, so any of these can be the cause:

1. The engine changes of this branch.
2. The Lucy project was reset to its last commit (scenes, prefab, material), so its content differs from the build that
   was on the phone before.
3. The lightmaps of Lucy and Battle and the light probes of Lucy were baked again. The baked files of Lucy have the
   size of the old ones, its lightmap is identical byte for byte.

First steps:

1. Build the same Lucy project against `develop` (846ff00) and against this branch, run them in turns on the CL7. This
   alone tells 1 from 2 and 3.
2. If the branch is at fault, switch its parts off one at a time, the most suspicious first:
   - `GLBackend::WriteToPerDrawRing`: skip the call in `SubmitPerDrawData` and the pools are back. An unsynchronized map
     for every draw was only ever timed on a Mali-G71 driver of 2018; another driver may stall or copy the 4 MB buffer.
   - The resolve alias in `ForwardSceneRenderPath::PreRender` and the plain attach in `GLBackend::AttachColorTarget`:
     the multisampled texture is attached to a second framebuffer without samples.
   - `LocalVolumes` in `ForwardRenderPass::ProgramFor`: more programs, so more compiles in a scene with volumes. Lucy has
     a reflection probe.
   - The glow in the composite. It should not run in Lucy, whose UI keeps the old path.
3. Read the GPU and driver (`GL_RENDERER`, `GL_VERSION`), then toggle MSAA, SSAO, shadows and scale in the overlay.

## What the branch changes

| Change | Where |
|---|---|
| Per draw blocks go into a 4 MB ring per frame set through an unsynchronized map, native ES only | `GLBackend` |
| `LocalVolumes` define leaves the reflection volume code out of draws no volume reaches | `ibl.shader`, `ForwardPass` |
| No full screen copy of the frame where the driver resolves MSAA itself | `ForwardSceneRenderPath`, `Renderer`, `GLBackend` |
| Bloom's sum is added in the composite when FXAA, UI, SSR and DoF are off | `BloomPass`, `GammaTonemapFxaaPass`, `GameRenderer` |
| SSR resolve partly at 16 bit, depth and normal reads of the trace at level 0 | `ssrResolveFrag`, `ssrFrag`, `normalEncodingInc` |
| Parent lookup of the scene loader through a map instead of a search per entity | `Scene::DeSerializeImpV045` |

Shaders and library belong together, a game has to be packed again. The ring takes up to 12 MB (three sets).

## Measurements on the reference phone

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
| Ring of 4 MB buffers, unsynchronized map (in the branch) | 37.7 | 29.4 |
| Ring, `glBufferSubData` | no frame rate line within 11 s | |

Smaller findings, portrait: the reflection volume code cost 1.5 ms in small-scene without any volume in reach (forward
shader 46.7 to 28.0 arithmetic cycles in malioc); level 0 reads in the SSR trace saved about 2 ms of 151.

Picture, base against branch with SSAO off (its kernel is random at every start): small-scene 61 dB PSNR or more with the
defaults, FXAA on, MSAA off and bloom off; city 60.4 dB. Reflective is noisy: 44.7 dB between base and branch, 34.9 dB
between two runs of the base.

Not run: Vulkan, web, desktop. The changed C++ files were only syntax checked for web and Windows.

## Ideas left

- City is limited by the CPU on the S8: the size of the frame made no difference. The shadow pass is the largest part,
  35 % of the main thread.
- `Scene::GetFirstByName` walks all entities. Insomnia's `Game.cpp` calls it every frame, about 8 % of the main thread.
- SSR is still about 100 ms of the reflective scene. The previous normal and depth buffer is copied, swapping the two
  targets would save that.
- `Renderer::CopyTexture` seems to leave its source on nearest filtering, which would affect the upscale with SSR on. Not
  checked.
- A headless `ProbeBake --lm-apply` drops parameters only the editor knows when it saves the scene.
