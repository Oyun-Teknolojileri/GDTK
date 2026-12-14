/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "EditorText.h"

#include <Material.h>
#include <Mesh.h>

namespace ToolKit
{
  namespace Editor
  {

    TKDefineClass(EditorText, Text);

    EditorText::EditorText() {}

    EditorText::~EditorText() {}

    void EditorText::NativeConstruct()
    {
      Super::NativeConstruct();

      // Only its silhouette is used: the outline pass draws around it, the quad itself is never shown.
      m_selectionProxy = MakeNewPtr<Entity>();
      m_selectionProxy->AddComponent<MeshComponent>();
      m_selectionProxy->AddComponent<MaterialComponent>();
      m_selectionProxy->GetMaterialComponent()->SetFirstMaterial(
          GetMaterialManager()->GetCopyOfUnlitColorMaterial(false));

      UpdateSelectionProxy();
    }

    void EditorText::UpdateGeometry(bool byTexture)
    {
      Super::UpdateGeometry(byTexture);
      UpdateSelectionProxy();
    }

    EntityPtr EditorText::GetSelectionProxy()
    {
      m_selectionProxy->m_node->SetTransform(m_node->GetTransform());
      return m_selectionProxy;
    }

    Entity* EditorText::CopyTo(Entity* other) const
    {
      Entity* cpyNtt  = Super::CopyTo(other);
      EditorText* cpy = static_cast<EditorText*>(cpyNtt);
      cpy->UpdateSelectionProxy();

      return cpyNtt;
    }

    XmlNode* EditorText::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
    {
      XmlNode* node = Super::DeSerializeImp(info, parent);
      UpdateSelectionProxy();

      return node;
    }

    void EditorText::UpdateSelectionProxy()
    {
      if (m_selectionProxy == nullptr)
      {
        return;
      }

      const BoundingBox& box = GetBoundingBox();
      const Vec3 min         = box.min;
      const Vec3 max         = box.max;
      const float depth      = min.z;

      VertexArray vertices(6);
      vertices[0].pos            = min;
      vertices[1].pos            = Vec3(max.x, min.y, depth);
      vertices[2].pos            = Vec3(max.x, max.y, depth);
      vertices[3].pos            = min;
      vertices[4].pos            = Vec3(max.x, max.y, depth);
      vertices[5].pos            = Vec3(min.x, max.y, depth);

      MeshPtr mesh               = MakeNewPtr<Mesh>();
      mesh->m_clientSideVertices = vertices;
      mesh->CalculateAABB();

      m_selectionProxy->GetMeshComponent()->SetMeshVal(mesh);
      m_selectionProxy->InvalidateSpatialCaches();
    }

  } // namespace Editor
} // namespace ToolKit
