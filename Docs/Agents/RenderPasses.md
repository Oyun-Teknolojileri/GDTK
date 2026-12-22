# Pass / PassRequirements Conventions

Moved out of `AGENTS.md` so it loads only when the task needs it; `AGENTS.md` points here.

## Pass / PassRequirements Conventions

A pass is a single step in the render pipeline (bloom downsample, gamma tonemap,
forward opaque draw, etc.). Passes declare **what they need** via `PassRequirements`
and `Renderer::ApplyRequirements` does the actual binding in a deterministic order.
This replaces the older ad-hoc pattern of calling `renderer->SetTexture` /
`SetFramebuffer` / `BindProgram` from inside the pass.

### Rule of thumb

- **Declare, don't mutate.** A pass populates `m_requirements` in `PreRender()` (or in
  a callback like `onPreRender`) and then calls `ApplyRequirements(GetRenderer())`
  once. `Render()` itself becomes a pure draw call.
- **No manual `BindUniformBuffer` for slot 7 unless the pass does not use
  `ApplyRequirements`.** The descriptor-set binding for shared slots (slot 7 is the
  pass-specific UBO slot shared by Bloom, DoF, SSAO, SSR, gamma, outline, grid, gradient
  sky) is managed by `ApplyRequirements` reading `m_requirements.customUbos`.
- **Two full-quad passes per phase** when a pass uses two fragment shaders that
  must stay attached to their programs (e.g. Bloom's `m_downPass` + `m_upPass`).
  Sharing one quad across both phases let downsample state leak into the upsample draw.

### `PassRequirements` fields

| Field             | When to set                                                    |
|-------------------|----------------------------------------------------------------|
| `fragmentShader`  | Always (must be non-null before ApplyRequirements)             |
| `vertexShader`    | Always (must be non-null before ApplyRequirements)             |
| `program`         | Only if you already have a built `GpuProgramPtr` to reuse       |
| `frameBuffer`     | Where the pass writes color/depth                              |
| `clearBits`       | Color/depth/stencil mask -- defaults to `None`                  |
| `discardBits`     | Attachments nobody reads after the pass -- defaults to `None`. `Renderer::FinishPass` invalidates them, so it has to run before anything reads the framebuffer, an MSAA resolve included |
| `textures`        | Slot-indexed sampler bindings (`std::unordered_map<int, TexturePtr>`) |
| `semanticTextures`| Name-indexed sampler bindings (`std::unordered_map<String, TexturePtr>`). Resolved to slot AFTER program is bound -- safer than `textures` for unknown binding order. |
| `customUbos`      | Slot-indexed pass-specific UBO bindings (`std::unordered_map<int, UniformBuffer*>`) |
| `defines`         | `std::unordered_map<String, String>` of `#define`s applied to fragment shader before program build |
| `passState`       | Passive pipeline state (`RenderState` -- depth, blend override, stencil, scissor) |
| `scissorEnabled` / `scissor` | Per-pass scissor rectangle                          |

### Standard pass template (sub-pass pattern, like SSAOPass)

```cpp
// Pass.h
class TK_API MyPass : public Pass
{
 public:
  MyPass();
  void Render() override;
  void PreRender() override;
  void PostRender() override;

  // Optional: populate m_requirements in PreRender, override the default
  // Gather() that the base class calls.
  void GatherRequirements(PassRequirements& reqs) override;

 private:
  // Sub-passes are usually a FullQuadPass per phase. Two fragment shaders ->
  // two quad instances, each pinned to its own program in the constructor.
  FullQuadPassPtr m_subPass     = nullptr;
  FullQuadPassPtr m_subPass2    = nullptr;
  ShaderPtr       m_shaderA     = nullptr;
  ShaderPtr       m_shaderB     = nullptr;
};

// Pass.cpp
MyPass::MyPass() : Pass("MyPass")
{
  m_shaderA = GetShaderManager()->Create<Shader>(ShaderPath("a.shader", true));
  m_shaderB = GetShaderManager()->Create<Shader>(ShaderPath("b.shader", true));

  // Pin each quad to its own shader ONCE in the constructor (renderer not alive
  // yet is fine -- SetFragmentShader only stages the program, BindProgram is no-op).
  // Or do this once in PreRender if the renderer must be live.
  m_subPass  = MakeNewPtr<FullQuadPass>();
  m_subPass2 = MakeNewPtr<FullQuadPass>();
}

void MyPass::Render()
{
  // Each phase: build requirements, Apply, draw.
  PassRequirements reqA;
  reqA.fragmentShader = m_shaderA;
  reqA.vertexShader   = m_subPass->m_material->GetVertexShaderVal();
  reqA.program        = m_subPass->GetProgram();
  reqA.frameBuffer    = m_outputFramebuffer;
  reqA.customUbos[7]  = &m_passDataBuffer.GetBuffer();
  reqA.textures[0]    = m_inputTexture;

  ApplyRequirements(GetRenderer());
  m_subPass->Render();
}

void MyPass::PreRender()
{
  Pass::PreRender();
  // Update UBO data, decide which sub-pass runs, etc.
  m_passDataBuffer.m_data.someField = ...;
  m_passDataBuffer.Invalidate();
  m_passDataBuffer.Map();
}
```

### Common mistakes

1. **Setting a framebuffer in the quad's `m_params.frameBuffer` instead of the
   outer pass's `m_requirements.frameBuffer`.** The outer pass owns the destination;
   the quad just consumes it. With the Gather fallback `reqs.frameBuffer = m_params.frameBuffer`,
   this leaks old framebuffer state from a prior sub-pass call.
2. **Forgetting `Map()` after writing UBO data.** `Map()` only uploads when
   `m_invalid == true`. Call `Invalidate()` first or your UBO silently keeps
   last frame's data.
3. **Re-using one `FullQuadPass` for two fragment shaders.** Drift bugs (e.g. the
   downsample shader lingering into an upsample draw) come from this. Use one quad
   per shader.
4. **Calling `renderer->BindUniformBuffer(slot, ub)` from `onPreRender` when the
   pass uses `ApplyRequirements`.** Set `m_requirements.customUbos[slot] = ub` instead
   and let Apply stage the descriptor set.
5. **Implicit sampler binding via material's diffuse texture when the shader binds a
   different sampler name.** When `BloomPass` lost `s_diffuseColor` to a default
   texture, it was because the quad material's diffuse texture was bound to slot 0
   independently of the explicit `SetTexture(0, srcTex)` call. Either set the
   material's diffuse to match (`SetDiffuseTextureVal(srcTex)`) or use a different
   sampler slot to avoid the collision.
6. **Driving a per-job stencil/depth prepass through `ApplyRequirements`.** The
   `StencilRenderPass` write phase renders `m_params.RenderJobs`, each of which
   carries its own `Material->GetProgram()` with its own uniforms. If you call
   `ApplyRequirements` with `m_requirements.program = m_program` (the solidOverride
   material's program), every job gets the wrong program and the wrong uniform
   layout -- visible symptom: outline goes missing on Vulkan because the outline
   pass's stencil-mask reads stale values. The write phase is one of the few places
   that stays on the older `renderer->SetPassState + renderer->Render(jobs)` flow.
   See "Exceptions to the declarative flow" below.
7. **Pinning `m_requirements` state across draws.** `PassRequirements` lives on the
   quad for its whole life, so anything that is only written when "not set yet" keeps
   the value it had on the first draw. Slot 0 is exactly that trap: a `FullQuadPass`
   re-reads the material's diffuse texture into it on every draw, which is what lets a
   pass change its source by calling `material->SetDiffuseTextureVal(newSource)`. A
   pass that leaves the material diffuse alone and writes `reqs.textures[0]` by hand
   keeps that texture until something overwrites it. The bug that found this: with
   MSAA on, Bloom's bright pass sampled the resolved framebuffer; toggling MSAA off
   rebuilt the viewport target, but slot 0 still held the old resolved texture, so the
   glow of the frame before the toggle was composited over the live frame. A pass that
   has to own the requirements per draw (see the depth grid) resets them with
   `reqs = PassRequirements()` first.

   `program` is pinned the same way (`if (reqs.program == nullptr) reqs.program = m_program`),
   so a pass that switches a fragment shader **define** - which builds a different program
   variant - has to write the new program into the requirements itself. `BloomPass` found this
   with its former `BLOOM_BICUBIC` filter switch: without the write the composite kept drawing the
   variant it compiled first and the setting looked dead.

### When to override `GatherRequirements` vs. populate manually

- **Sub-class populates `m_requirements` in `PreRender()` or `Render()`** when the
  requirements are computed per-frame (e.g. camera-dependent state, dynamic UBOs).
- **Override `GatherRequirements`** when the same pass can be called from multiple
  places (e.g. `RunSubPass` in SSAOPass) and you want a single canonical builder.
  Use `if (reqs.fragmentShader == nullptr) reqs.fragmentShader = ...` so callers can
  still override fields by populating them first.

### When Apply is called

- Once at the top of `Render()`, before any draws.
- Inside `RenderSubPass(subPass)` (via `FullQuadPass::PreRender`), so nested passes
  get a fresh descriptor-set flush before their draw.
- NOT called from `RenderSubPass` for `Pass`-derived sub-passes that don't extend
  `FullQuadPass` -- those must call `ApplyRequirements` themselves.

### Exceptions to the declarative flow

The declarative `ApplyRequirements` flow assumes the pass draws with **one** program
that the pass owns. Two cases break this assumption and stay on the older imperative
flow:

1. **Per-job stencil / depth prepass** (e.g. `StencilRenderPass` write phase,
   hypothetical depth-prepass). The phase takes a `RenderJobArray` and lets
   `renderer->Render(jobs)` select the program per job from `job.Material`. Binding a
   single program via `ApplyRequirements` would shadow the per-job programs and break
   the entire draw.
   ```cpp
   // StencilRenderPass::Render -- known exception, do not migrate.
   renderer->SetPassState(m_writePassState);
   renderer->Render(*m_params.RenderJobs);
   ```
   Framebuffer + clear still come from `PreRender`'s `renderer->SetFramebuffer`.
   The post-write copy sub-phase (`m_copyStencilSubPass`) is a separate quad and
   uses the normal declarative flow.

2. **Passes that call `renderer->Render(jobs)` with `m_program` deliberately
   pre-bound** to set a non-default state (e.g. wireframe overlay) before per-job
   draws take over. Same problem as #1: if you set `m_requirements.program` to
   `m_program` you shadow the per-job programs. Only do the pre-bind in `PreRender`
   so the actual `Render()` stays imperative.

If you find a new third exception, document it here with the failing symptom.
