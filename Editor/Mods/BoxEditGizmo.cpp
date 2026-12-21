/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "BoxEditGizmo.h"

#include <Camera.h>
#include <DirectionComponent.h>
#include <Material.h>
#include <MathUtil.h>
#include <Mesh.h>

namespace ToolKit
{
  namespace Editor
  {

    // BoxEditGizmo
    //////////////////////////////////////////

    TKDefineClass(BoxEditGizmo, Gizmo);

    BoxEditGizmo::BoxEditGizmo() : Gizmo({false, 1.0f, 1.0f, false})
    {
      // 6 handles for 6 faces: +X, -X, +Y, -Y, +Z, -Z
      // We map them to AxisLabel X(0)..XY(5) just to reuse the existing grab mechanism.
      m_handles.resize(6);
      for (int i = 0; i < 6; i++)
      {
        GizmoHandle* handle   = new GizmoHandle();
        handle->m_params.axis = static_cast<AxisLabel>(i);
        handle->m_params.type = GizmoHandle::SolidType::Cube;
        m_handles[i]          = handle;
      }
    }

    BoxEditGizmo::~BoxEditGizmo() {}

    EditorBillboardBase::BillboardType BoxEditGizmo::GetBillboardType() const { return BillboardType::BoxEdit; }

    void BoxEditGizmo::SetTargetBox(const BoundingBox& box)
    {
      if (box.min != m_targetBox.min || box.max != m_targetBox.max)
      {
        m_targetBox    = box;
        m_handlesDirty = true;
      }
    }

    const BoundingBox& BoxEditGizmo::GetTargetBox() const { return m_targetBox; }

    BoxFace BoxEditGizmo::GetGrabbedFace() const
    {
      AxisLabel grabbed = GetGrabbedAxis();
      if (grabbed == AxisLabel::None)
      {
        return BoxFace::None;
      }

      int index = static_cast<int>(grabbed);
      if (index >= 0 && index < 6)
      {
        return static_cast<BoxFace>(index);
      }

      return BoxFace::None;
    }

    void BoxEditGizmo::SetWorldTransform(const Mat4& transform)
    {
      if (transform != m_worldTransform)
      {
        m_worldTransform = transform;
        m_handlesDirty   = true;
      }
    }

    const Mat4& BoxEditGizmo::GetWorldTransform() const { return m_worldTransform; }

    Vec3 BoxEditGizmo::GetFaceNormalLocal(BoxFace face)
    {
      switch (face)
      {
        case BoxFace::PosX:
          return Vec3(1.0f, 0.0f, 0.0f);
        case BoxFace::NegX:
          return Vec3(-1.0f, 0.0f, 0.0f);
        case BoxFace::PosY:
          return Vec3(0.0f, 1.0f, 0.0f);
        case BoxFace::NegY:
          return Vec3(0.0f, -1.0f, 0.0f);
        case BoxFace::PosZ:
          return Vec3(0.0f, 0.0f, 1.0f);
        case BoxFace::NegZ:
          return Vec3(0.0f, 0.0f, -1.0f);
        default:
          return ZERO;
      }
    }

    Vec3 BoxEditGizmo::GetFaceNormalWorld(BoxFace face) const
    {
      Vec3 localNormal = GetFaceNormalLocal(face);
      Vec3 worldNormal = Vec3(m_worldTransform * Vec4(localNormal, 0.0f));
      return glm::normalize(worldNormal);
    }

    AxisLabel BoxEditGizmo::HitTest(const Ray& ray) const
    {
      float closestT    = TK_FLT_MAX;
      AxisLabel closest = AxisLabel::None;

      for (int i = 0; i < 6; i++)
      {
        if (m_handles[i]->m_mesh == nullptr)
        {
          continue;
        }

        // Direct world-space AABB hit test using the handle's offset mesh.
        m_handles[i]->m_mesh->CalculateAABB();
        float t;
        if (RayBoxIntersection(ray, m_handles[i]->m_mesh->m_boundingBox, t))
        {
          if (t < closestT)
          {
            closestT = t;
            closest  = static_cast<AxisLabel>(i);
          }
        }
      }

      return closest;
    }

    void BoxEditGizmo::LookAt(CameraPtr cam, float windowHeight)
    {
      // Sync target box from the component before rendering so handles don't lag.
      if (m_preRenderCallback)
      {
        m_preRenderCallback();
      }

      // The handles are sized per view, so another viewport or a moved camera makes them anew. The
      // scale is the viewport height in perspective and the world size of a pixel in orthographic.
      const bool orthographic = cam->IsOrtographic();
      const Vec3 position     = cam->m_node->GetTranslation();
      const Vec3 direction    = cam->GetComponent<DirectionComponent>()->GetDirection();
      const float worldPerPixel =
          orthographic ? windowHeight : 2.0f * glm::tan(cam->Fov() * 0.5f) / glm::max(windowHeight, 1.0f);

      if (position != m_viewPosition || direction != m_viewDirection || worldPerPixel != m_worldPerPixel ||
          orthographic != m_viewIsOrthographic)
      {
        m_viewPosition       = position;
        m_viewDirection      = direction;
        m_worldPerPixel      = worldPerPixel;
        m_viewIsOrthographic = orthographic;
        m_handlesDirty       = true;
      }

      if (m_handlesDirty)
      {
        GenerateHandles();
      }

      // No billboard behavior   gizmo is world-space.
      // Keep node at identity so world-space handle vertices render correctly.
      m_node->SetTransform(Mat4(1.0f));
    }

    void BoxEditGizmo::Update(float deltaTime) { GenerateHandles(); }

    float BoxEditGizmo::GetHandleSizeAt(const Vec3& position) const
    {
      if (m_viewIsOrthographic)
      {
        return g_boxEditHandlePixels * m_worldPerPixel;
      }

      // Depth along the view direction, not the distance: that is what the projection divides by.
      const float depth = glm::dot(position - m_viewPosition, m_viewDirection);
      return glm::max(depth, 0.0f) * g_boxEditHandlePixels * m_worldPerPixel;
    }

    void BoxEditGizmo::GenerateHandles()
    {
      Vec3 boxCenter = m_targetBox.GetCenter();
      Vec3 boxSize   = m_targetBox.max - m_targetBox.min;
      Vec3 halfSize  = boxSize * 0.5f;

      // Rotation of the box without its scale, which would stretch the handles.
      Mat3 rotation  = Mat3(m_worldTransform);
      for (int axis = 0; axis < 3; axis++)
      {
        rotation[axis] /= glm::max(glm::length(rotation[axis]), g_boxEditMinExtent);
      }

      // Local-space face center offsets from box center.
      Vec3 localOffsets[6] = {
          Vec3(halfSize.x, 0.0f, 0.0f),  // +X
          Vec3(-halfSize.x, 0.0f, 0.0f), // -X
          Vec3(0.0f, halfSize.y, 0.0f),  // +Y
          Vec3(0.0f, -halfSize.y, 0.0f), // -Y
          Vec3(0.0f, 0.0f, halfSize.z),  // +Z
          Vec3(0.0f, 0.0f, -halfSize.z), // -Z
      };

      Vec3 faceColors[6] = {
          g_gizmoColor[0],
          g_gizmoColor[0], // X faces = red
          g_gizmoColor[1],
          g_gizmoColor[1], // Y faces = green
          g_gizmoColor[2],
          g_gizmoColor[2], // Z faces = blue
      };

      for (int i = 0; i < 6; i++)
      {
        // A box without an extent on an axis has no face to drag on that axis. Scaling a mesh
        // that is flat there can not give it a thickness, it would only inflate the node scale.
        if (boxSize[i / 2] <= g_boxEditMinExtent)
        {
          m_handles[i]->m_mesh = nullptr;
          continue;
        }

        // Transform face center to world space.
        Vec3 worldFaceCenter  = Vec3(m_worldTransform * Vec4(boxCenter + localOffsets[i], 1.0f));

        const float handleDim = GetHandleSizeAt(worldFaceCenter);
        if (handleDim <= 0.0f)
        {
          m_handles[i]->m_mesh = nullptr;
          continue;
        }

        GizmoHandle::Params p;
        p.axis      = static_cast<AxisLabel>(i);
        p.type      = GizmoHandle::SolidType::Cube;
        p.solidDim  = Vec3(handleDim);
        p.translate = worldFaceCenter;
        p.scale     = Vec3(1.0f);
        p.normals   = Mat3(1.0f);
        p.toeTip    = Vec3(0.0f);
        p.worldLoc  = worldFaceCenter;
        p.grabDir   = ZERO;
        p.grabPnt   = ZERO;

        if (IsGrabbed(p.axis))
        {
          p.color = g_selectHighLightPrimaryColor;
        }
        else if (m_lastHovered == p.axis)
        {
          p.color = g_selectHighLightSecondaryColor;
        }
        else
        {
          p.color = faceColors[i];
        }

        // Generate handle mesh as a simple cube at face center.
        MaterialPtr material = GetMaterialManager()->GetCopyOfUnlitColorMaterial(false);
        material->SetColorVal(p.color);

        CubePtr solid = MakeNewPtr<Cube>();
        solid->SetCubeScaleVal(p.solidDim);

        MeshPtr mesh     = solid->GetComponent<MeshComponent>()->GetMeshVal();
        mesh->m_material = material;

        // Rotate and translate vertices to world space.
        mesh->UnInit();
        for (Vertex& v : mesh->m_clientSideVertices)
        {
          v.pos   = rotation * v.pos; // Rotate cube to match entity orientation.
          v.pos  += worldFaceCenter;  // Translate to face center.
          v.norm  = rotation * v.norm;
        }
        mesh->Init();

        m_handles[i]->m_params = p;
        m_handles[i]->m_mesh   = mesh;
      }

      Consume();
      m_handlesDirty = false;
    }

  } // namespace Editor
} // namespace ToolKit
