# SSAO cost on the phone, 2026-12-23

Status: written into the engine on `perf/shadow-gpu`, on top of `3904235`. How it works is in `gdtk-overview.md` ("Depth
sharing between the pre process pass and the frame", "The cost of ambient occlusion"); this file keeps the numbers.

Phone: TECNO CL7 (PowerVR), Lucy settings (1218x540, MSAA 2x, HDR, both half resolution options off), camera walking.

## Result

`3904235` and the final code, measured one after the other on the same evening:

| Scene | Frame before | Frame now | Main thread before | Main thread now |
|---|---|---|---|---|
| Battle | 35.2 ms | 29.1 ms | 27.1 ms | 16.6 ms |
| City | 37.3 ms | 31.1 ms | 32.6 ms | 21.6 ms |

Most of it is not the occlusion itself but the second drawing of the scene for the normal and depth buffer: fewer draws
(sorted by mesh), smaller programs, and no copy, load or store that nobody needs.

## The half resolution options

`HalfResolutionForwardPreProcess` (engine) and `SSAOHalfResolution` (scene) work as before, target sizes included; with
both on the occlusion runs at a quarter of the frame's width and height. The pictures match `3904235` with all four
combinations: 0 to 18 of 518000 pixels move by 3 to 12 steps of 255, about 3 by more, where two surfaces have the same
depth. 150 to 830 pixels move by one step, from the cheaper maths. The frame time with the options on was not measured.

## The blur that was not taken

Occlusion and depth in one RG16F target save the depth copy and one fetch per tap. In the finished code that is worth
0.65 ms in Battle and 0.4 ms in City. It changes the blur, and the more the lower the resolution:

| Pixels that move by 3 to 12 steps | Battle | Dungeon | City |
|---|---|---|---|
| Both options off | 2417 | 1255 | 2292 |
| Normal and depth half | 4127 | 2576 | 4467 |
| SSAO half | 5688 | 2848 | 6465 |
| Both half | 10005 | 8158 | 16620 |

Against the full resolution picture it is neither better nor worse than the old blur, only different.

## Fixed on the way

- Two objects with one mesh and different normal maps could share the first one's map in the normal and depth buffer.
- A target the driver resolves by itself (`GL_EXT_multisampled_render_to_texture`) never got its sampler state and read as
  zero when sampled directly. The copy that is gone now had hidden it; depth of field without SSAO broke on it.

## Not measured

Mali and Adreno, and the frame time in Dungeon and Lucy.

## How to test

- PC tools: `~/tk_bench/ssao/desktop`. The phone path on the PC needs `PC_ES=1 TK_MSRT=1
  MESA_LOADER_DRIVER_OVERRIDE=zink`. `TK_MSRT=1` alone with MSAA draws a black picture on the desktop, so comparing with
  it proves nothing.
- `PC_PREHALF`, `PC_AOHALF`, `PC_SSR` and `PC_DOF` switch the options in `piccmp_ssao.cpp`.
