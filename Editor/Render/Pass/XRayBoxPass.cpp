/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "XRayBoxPass.h"

#include "Material.h"
#include "Mesh.h"
#include "MeshComponent.h"
#include "Primative.h"
#include "ToolKit.h"
#include "Util.h"

#include <DebugNew.h>

namespace ToolKit
{
  namespace Editor
  {

    namespace
    {
      /** How much of the scene behind it one wall covers. */
      constexpr float WallAlpha     = 0.16f;

      /** Brightness of the walls across x, y and z. */
      constexpr float WallShades[3] = {0.8f, 1.0f, 0.55f};
    } // namespace

    XRayBoxPass::XRayBoxPass() : Pass("XRayBoxPass")
    {
      // Over the whole frame, whatever is nearer, and leaving no depth of its own.
      m_passState.depthFunction     = CompareFunctions::FuncAlways;
      m_passState.depthWriteEnabled = false;

      const Vec2 corners[]          = {Vec2(-0.5f, -0.5f),
                                       Vec2(0.5f, -0.5f),
                                       Vec2(0.5f, 0.5f),
                                       Vec2(-0.5f, -0.5f),
                                       Vec2(0.5f, 0.5f),
                                       Vec2(-0.5f, 0.5f)};

      for (int axis = 0; axis < AxisCount; ++axis)
      {
        MeshPtr mesh = MakeNewPtr<Mesh>();
        for (float side : {-0.5f, 0.5f})
        {
          for (const Vec2& corner : corners)
          {
            Vertex vertex;
            vertex.pos[axis]                   = side;
            vertex.pos[(axis + 1) % AxisCount] = corner.x;
            vertex.pos[(axis + 2) % AxisCount] = corner.y;
            vertex.norm                        = Vec3(0.0f);
            vertex.norm[axis]                  = glm::sign(side);
            mesh->m_clientSideVertices.push_back(vertex);
          }
        }

        MaterialPtr material    = GetMaterialManager()->GetCopyOfUnlitColorMaterial(false);
        material->blendFunction = BlendFunction::SRC_ALPHA_ONE_MINUS_SRC_ALPHA;
        material->cullMode      = CullingType::TwoSided;
        material->SetAlphaVal(WallAlpha);

        mesh->m_material = material;
        mesh->CalculateAABB();
        m_wallMeshes[axis]    = mesh;
        m_wallMaterials[axis] = material;
      }

      const BoundingBox unitBox(Vec3(-0.5f), Vec3(0.5f));
      m_edges = CreateBoundingBoxDebugObject(unitBox, Vec3(1.0f), 2.0f);
    }

    void XRayBoxPass::PreRender()
    {
      Pass::PreRender();

      for (int axis = 0; axis < AxisCount; ++axis)
      {
        m_wallMaterials[axis]->SetColorVal(m_params.Color * WallShades[axis]);
        m_wallMeshes[axis]->Init();
      }

      MeshPtr edges = m_edges->GetMeshComponent()->GetMeshVal();
      edges->m_material->SetColorVal(m_params.Color);
      edges->Init();
    }

    void XRayBoxPass::Render()
    {
      Renderer* renderer = GetRenderer();
      if (renderer == nullptr || m_params.Cam == nullptr || m_params.Boxes.empty())
      {
        return;
      }

      renderer->SetFramebuffer(m_params.FrameBuffer, GraphicBitFields::None);
      renderer->SetCamera(m_params.Cam, true);
      renderer->SetPassState(m_passState);

      for (const Mat4& box : m_params.Boxes)
      {
        RenderJob job;
        job.WorldTransform = box;
        for (const MeshPtr& walls : m_wallMeshes)
        {
          job.Mesh     = walls.get();
          job.Material = walls->m_material.get();
          renderer->RenderWithProgramFromMaterial(job);
        }

        const MeshPtr& edges = m_edges->GetMeshComponent()->GetMeshVal();
        job.Mesh             = edges.get();
        job.Material         = edges->m_material.get();
        renderer->RenderWithProgramFromMaterial(job);
      }
    }

    void XRayBoxPass::PostRender() { Pass::PostRender(); }

  } // namespace Editor
} // namespace ToolKit
