/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "ForwardPass.h"
#include "Material.h"
#include "Pass.h"
#include "Texture.h"

#include <tuple>

namespace ToolKit
{
  /**
   * This pass creates a frame buffer that contains normal of the scene, depth in the view space.
   * If this pass exist, the depth of the scene is constructed and upcoming passes uses the existing
   * depth buffer without write to enable early z kill in the fragment shader.
   **/
  class TK_API ForwardPreProcessPass : public Pass
  {
   public:
    ForwardPreProcessPass();

    /**
     * (Re)builds the normal and depth target for a frame of the given size.
     * @param width is the target's width in pixels.
     * @param height is the target's height in pixels.
     * @param sampleCount is the sample count the frame is drawn with, so the two agree.
     * @param shareDepth is whether the frame's own depth attachment may be borrowed for the early z test.
     *        False makes the pass build one of its own; see the implementation for when that has to happen.
     */
    void InitBuffers(int width, int height, MsaaSampleCount sampleCount, bool shareDepth);

    /** Whether the pass draws into the frame's own depth, as InitBuffers decided. It has cleared that depth then. */
    bool SharesFrameDepth() const { return m_sharesFrameDepth; }

    void Render() override;
    void PreRender() override;
    void PostRender() override;

   public:
    ForwardRenderPassParams m_params;
    MaterialPtr m_linearMaterial        = nullptr;
    FramebufferPtr m_framebuffer        = nullptr;
    FramebufferPtr m_resolveFramebuffer = nullptr;

    RenderTargetPtr m_normalDepthRt     = nullptr;

    /** Pass-owned passive RenderState. Forces depth test/write on and FuncLess so a material
     *  with depth-write off cannot corrupt the prepass normal/depth output. */
    RenderState m_passState;

    /** Write the per pixel roughness next to the depth. Only the screen space reflections read it. */
    bool m_writeRoughness = false;

   private:
    /** One object of the pass, with everything two of them have to agree on to share a draw. */
    struct PrepassDraw
    {
      bool skinned             = false;
      bool normalMapped        = false;
      const Mesh* mesh         = nullptr;
      const Material* material = nullptr; //!< Null when the draw reads nothing of it.
      CullingType cullMode     = CullingType::Back;
      bool cullFlip            = false;
      int job                  = 0; //!< Index in the job array, which settles the order of equal draws.

      /** The program first and then the mesh, which is what puts equal draws next to each other. */
      auto Key() const { return std::tie(skinned, normalMapped, mesh, material, cullMode, cullFlip); }
    };

    /**
     * Draws a range of jobs, equal ones together.
     *
     * The jobs come sorted by material, which scatters the objects of one mesh. This pass writes normals and depth,
     * so it orders them by mesh on its own and looks at the material only where the draw reads it.
     */
    void RenderRange(RenderJobItr begin, RenderJobItr end, bool masked);

    /** Whether the driver writes the resolved samples into the target's own texture. */
    bool ResolvedByDriver();

    /** The program that carries no more than the draw needs, built when the range first asks for it. */
    const GpuProgramPtr& ProgramFor(const PrepassDraw& draw, bool masked);

    /** Programs of the range being drawn, by skinned and normal mapped. */
    GpuProgramPtr m_programs[2][2];

    /** The range being drawn. A member to keep its memory from frame to frame. */
    std::vector<PrepassDraw> m_draws;

    bool m_sharesFrameDepth = false;

    /** Model matrices of the run being drawn. A member to keep its memory from draw to draw. */
    std::vector<InstanceRows> m_runInstances;
  };

  typedef std::shared_ptr<ForwardPreProcessPass> ForwardPreProcessPassPtr;

} // namespace ToolKit
