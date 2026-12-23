/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "FullQuadPass.h"

#include "Camera.h"
#include "Material.h"
#include "Mesh.h"
#include "Shader.h"
#include "ToolKit.h"

#include <DebugNew.h>

namespace ToolKit
{

  FullQuadPass::FullQuadPass() : Pass("FullQuadPass")
  {
    m_quad           = MakeNewPtr<Quad>();

    m_material       = MakeNewPtr<Material>();
    ShaderPtr shader = GetShaderManager()->Create<Shader>(ShaderPath("fullQuadVert.shader", true));
    m_material->SetVertexShaderVal(shader);

    // Fullscreen quad passive defaults: write nothing to depth, accept every fragment.
    m_passState.depthTestEnabled  = false;
    m_passState.depthWriteEnabled = false;
    m_passState.depthFunction     = CompareFunctions::FuncAlways;
  }

  void FullQuadPass::Render()
  {
    // Pure draw call. State was bound by ApplyRequirements in PreRender.
    Renderer* renderer = GetRenderer();
    RenderJobArray jobs;
    RenderJobProcessor::CreateRenderJobs(jobs, m_quad);
    renderer->Render(jobs);
  }

  void FullQuadPass::PreRender()
  {
    // Gpu Program should be bound before calling FulQuadPass Render
    Pass::PreRender();
    Renderer* renderer  = GetRenderer();

    MeshComponentPtr mc = m_quad->GetMeshComponent();
    MeshPtr mesh        = mc->GetMeshVal();
    mesh->m_material    = m_material;
    mesh->Init();

    m_material->blendFunction = m_params.blendFunc;
    SetFragmentShader(m_material->GetFragmentShaderVal(), renderer);

    // Build the declarative requirements for the upcoming draw. Only fill in fields the
    // subclass didn't already populate — caller (e.g. SSAOPass) injects customUbos /
    // semanticTextures through m_requirements before RenderSubPass runs.
    GatherRequirements(m_requirements);

    // Apply: program/framebuffer/state/UBOs/textures bind in correct order.
    ApplyRequirements(renderer);
  }

  void FullQuadPass::GatherRequirements(PassRequirements& reqs)
  {
    // The shaders and the program always come from the quad, never from what reqs already holds: reqs lives as
    // long as the quad does, so filling them only while empty pinned the first program for good. A pass that
    // changed a define at run time then fed the new uniforms to the old variant - the reflections went from 32
    // to 64 steps with a loop that still ended at 32, and stopped half way.
    reqs.fragmentShader          = m_material->GetFragmentShaderVal();
    reqs.vertexShader            = m_material->GetVertexShaderVal();
    reqs.program                 = m_program;

    // Always pull framebuffer + clearBits from the quad's m_params. Stale values from a
    // prior RenderSubPass (e.g. SSAOPass::RunSubPass injecting m_quadPass->m_requirements
    // for its own draw) must NOT leak into GammaTonemapFxaaPass's draw, or the gamma
    // compositing ends up on the wrong framebuffer and the editor sees pre-tonemap colors.
    reqs.frameBuffer             = m_params.frameBuffer;
    reqs.clearBits               = m_params.clearFrameBuffer;

    // Re-derive passive state from defaults + the caller's stencil op. Always overlay our
    // depth-off / FuncAlways defaults so a caller can opt out per-field by changing
    // m_passState first.
    m_passState.stencilOperation = m_params.stencilOp;
    reqs.passState               = m_passState;

    // Inherit the texture the outer pass pushed into the material (e.g. diffuse slot 0). The inheritance
    // is refreshed on every draw, not only when the slot is empty: reqs lives as long as the quad does,
    // so filling slot 0 once pinned it for the rest of the quad's life, and a pass whose source changes
    // - the frame's colour attachment after an MSAA toggle, a post process's copy target - kept sampling
    // the texture it bound first. Bloom did exactly that: after MSAA was switched on or off the bright
    // pass read the previous frame's target forever, and the stale glow was composited over the live
    // frame.
    if (m_material->GetDiffuseTextureVal() != nullptr)
    {
      reqs.textures[0] = m_material->GetDiffuseTextureVal();
    }
  }

  void FullQuadPass::PostRender()
  {
    Pass::PostRender();
    Renderer* renderer = GetRenderer();
    renderer->FinishPass();
  }

  void FullQuadPass::SetFragmentShader(ShaderPtr fragmentShader, Renderer* renderer)
  {
    ShaderPtr frag = m_material->GetFragmentShaderVal();
    if (frag != fragmentShader)
    {
      m_material->SetFragmentShaderVal(fragmentShader);
      frag = fragmentShader;
    }

    ShaderPtr vert = m_material->GetVertexShaderVal();

    m_program      = renderer->GetGpuProgramManager()->CreateProgram(vert, frag);
    renderer->BindProgram(m_program);
  }

} // namespace ToolKit
