# LightProbeBake

Path traced diffuse global illumination, baked offline: light probe volumes (spherical harmonics
per probe, written to a `.pbs`) and lightmaps (an irradiance atlas per mesh set, written to a
`.lmp`). The engine only samples the results; the bake itself lives here, in a library the editor
links and a command line tool runs headless. A game and the web build never carry it.

```
Modules/LightProbeBake/
  Module.cmake              declares the target (CMake/ToolKitModules.cmake)
  CMakeLists.txt            LightProbeBake static library + the ProbeBake executable
  Source/
    LightProbeBake.h/.cpp   probe bake entry points: Bake, TraceBakeScene
    LightmapBake.h/.cpp     lightmap bake: Prepare / Bake / Apply
    BakeScene.h/.cpp        snapshot of a scene as plain data (triangles, materials, lights, sky)
    BakeTypes.h             the plain data the tracer works on
    Bvh.h/.cpp              static triangle BVH
    PathTracer.h/.cpp       CPU path tracer (Lambert, emissive, sky; diffuse only)
    GpuPathTracer.h/.cpp    the same transport in a compute shader, OpenGL 4.3 device
    GpuVulkan.cpp           Vulkan device of the GPU tracer
    GpuTraceDevice.h        the per API device interface
    ProbeValidity.h/.cpp    which probe positions can measure light (no probes in walls)
    ProbeRefine.h/.cpp      where the volume needs a finer lattice (varying density levels)
    Sh.h                    real spherical harmonics, L1 / L2, in the shader's basis order
  Shaders/GpuTrace.comp     GPU tracer kernels, one GLSL source for both APIs
  CMake/EmbedShaderText.cmake  embeds GpuTrace.comp as text for OpenGL
  ThirdParty/xatlas/        lightmap uv unwrap (MIT, vendored unmodified)
  Tools/ProbeBakeMain.cpp   ProbeBake, the headless front end
```

## How a bake runs

Both bakes split the work by thread the same way:

1. **Snapshot**, on the thread that owns the scene. `BakeScene` copies world space triangles, the
   material fields that matter, the lights and the sky into plain data. After that the bake holds no
   engine object, so the scene may be edited and the editor keeps drawing while it runs, and the
   lifetime rules in `AGENTS.md` are satisfied by construction.
2. **Trace**, on any thread. The BVH is built over the snapshot and every probe or texel is path
   traced - on the GPU when a Vulkan device or an OpenGL 4.3 context can be had, on the CPU
   otherwise (or when asked to). The sampling seed is derived from the probe index, so the editor and
   ProbeBake produce the same bytes.
3. **Apply**, back on the scene thread: the probe bake writes the `.pbs` that the volume reloads;
   `ApplyLightmapBake` adds or updates the `LightmapComponent`s and clears entities the bake no
   longer covers.

Every entry point takes a progress callback and a cancel token.

## Entry points

- **Editor.** The light probe volume component bakes its volume
  (`EditorLightProbeVolumeComponent`); World Settings -> Lightmap and the `BakeLightmaps` console
  command bake the scene's lightmaps (`Editor/Source/LightmapBaker.h`). Both run on a thread of their
  own with a progress bar and Cancel.
- **ProbeBake** (`Bin<Config>/ProbeBake`), headless on the engine's null backend, for a CI box or a
  stale bake: `--scene` / `--root` pick the scene, `--out` the pool, `--lightmap <file.lmp>` bakes
  lightmaps instead, `--cpu` skips the GPU tracer, `--selftest` runs the analytic checks, and
  `--inspect` / `--sample` / `--pick` diagnose a baked pool at a point. `--help` lists the rest.
  `--lightmap` opens a hidden GL 4.3 context for the GPU tracer; `SDL_VIDEODRIVER=offscreen` serves
  a box with no display.

## Building

A host-only static library (`TK_MODULE_TARGET ON`): added on desktop builds, never on Web or
Android. The Vulkan tracer needs `glslc` from the Vulkan SDK at build time to compile
`GpuTrace.comp` to SPIR-V; without it the module builds with the OpenGL tracer only and says so at
configure time. The Vulkan loader is opened at run time, so there is no link dependency on it.

## Further reading

`gdtk-overview.md`: section 6.3 (`ProbeVolume`, the probe volume component and the ProbeBake
diagnosis flags) and section 6.3.2 (lightmaps: vertex layout, render jobs, the bake steps, the GPU
tracer, entry points and limits).
