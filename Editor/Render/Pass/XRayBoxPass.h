/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file XRayBoxPass.h
 */

#include "EditorTypes.h"
#include "Pass.h"

namespace ToolKit
{
  namespace Editor
  {

    /**
     * Draws boxes as see through walls over everything in the frame, so the space a box covers reads
     * through the scene's own geometry. The box edit tool shows the boxes it works on with it.
     */
    class TK_EDITOR_API XRayBoxPass : public Pass
    {
     public:
      XRayBoxPass();

      void Render() override;
      void PreRender() override;
      void PostRender() override;

      struct Params
      {
        CameraPtr Cam              = nullptr;
        FramebufferPtr FrameBuffer = nullptr;

        /** World transform of every box; each takes the cube of side one around the origin to its box. */
        std::vector<Mat4> Boxes;
        Vec3 Color = Vec3(1.0f);
      } m_params;

     private:
      static constexpr int AxisCount = 3;

      /** The two walls across each axis, and their material: a shade per axis tells the walls apart. */
      MeshPtr m_wallMeshes[AxisCount];
      MaterialPtr m_wallMaterials[AxisCount];

      /** The box's edges. */
      LineBatchPtr m_edges = nullptr;

      RenderState m_passState;
    };

    typedef std::shared_ptr<XRayBoxPass> XRayBoxPassPtr;

  } // namespace Editor
} // namespace ToolKit
