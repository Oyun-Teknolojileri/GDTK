/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "View.h"

#include "App.h"
#include "MaterialView.h"
#include "PropInspectorWindow.h"

#include <FileManager.h>
#include <Mesh.h>
#include <ToolKit.h>

namespace ToolKit
{
  namespace Editor
  {

    View::View(const StringView viewName) : m_viewName(viewName) {}

    View::~View() {}

    bool View::IsTextInputFinalized()
    {
      return (ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_Enter) ||
              ImGui::IsKeyPressed(ImGuiKey_Tab));
    }

    bool View::DropZone(uint64 fallbackIcon,
                        const String& file,
                        std::function<void(DirectoryEntry& entry)> dropAction,
                        const String& dropName,
                        bool isEditable)
    {
      DirectoryEntry dirEnt;

      // A drop zone can be passed an empty file when it is used purely as a
      // drop target with no asset set yet (e.g. the bricks placement zone).
      // In that state there is no file to look up and no thumbnail to show, so
      // skip the whole existing-asset path: it would otherwise run filesystem
      // checks on an empty path and risks feeding ImGui an empty id. The
      // caller-supplied icon is used as-is.
      bool hasFile   = !file.empty();
      bool fileExist = false;

      if (hasFile)
      {
        fileExist                             = GetFileManager()->CheckFileFromResources(file);
        FolderWindowRawPtrArray folderWindows = GetApp()->GetAssetBrowsers();
        for (FolderWindow* folderWnd : folderWindows)
        {
          if (folderWnd->GetFileEntry(file, dirEnt))
          {
            fileExist = true;
          }
        }
      }

      uint64 iconId                      = fallbackIcon;
      ThumbnailManager* thumbnailManager = GetThumbnailManager();

      if (hasFile)
      {
        if (dirEnt.m_ext.length())
        {
          thumbnailManager->TryGetThumbnail(iconId, dirEnt);
        }
        else if (fileExist)
        {
          DecomposePath(file, &dirEnt.m_rootPath, &dirEnt.m_fileName, &dirEnt.m_ext);
          thumbnailManager->TryGetThumbnail(iconId, dirEnt);
        }
      }

      if (!dropName.empty())
      {
        ImGui::Text(dropName.c_str());
      }

      // The ImGui id doubles as the widget's identity. With no file the raw
      // file string is empty, which would leave every empty drop zone sharing
      // one id; fall back to the drop name so each stays addressable.
      String imgId = file;
      if (imgId.empty())
      {
        imgId = dropName.empty() ? String("DropZone") : dropName;
      }

      bool pressed  = UI::ImageButton(imgId.c_str(), ConvertUIntImGuiTexture(iconId), ImVec2(48.0f, 48.0f));

      bool clicked  = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
      clicked      &= ImGui::IsItemHovered();

      if (isEditable && ImGui::BeginDragDropTarget())
      {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("BrowserDragZone"))
        {
          const FileDragData& dragData = FolderView::GetFileDragData();
          DirectoryEntry& entry        = *dragData.Entries[0]; // get first entry
          dropAction(entry);
        }

        ImGui::EndDragDropTarget();
      }

      // Show file info.
      String info = "Drop zone";
      if (!file.empty() && !dirEnt.m_fileName.empty())
      {
        info = "";
        if (ResourceManager* man = dirEnt.GetManager())
        {
          auto textureRepFn = [&info, file](const TexturePtr& t) -> void
          {
            if (t)
            {
              String file, ext;
              DecomposePath(t->GetFile(), nullptr, &file, &ext);

              info += "Texture: " + file + ext + "\n";
              info += "Width: " + std::to_string(t->m_width) + "\n";
              info += "Height: " + std::to_string(t->m_height);
            }
          };

          if (man->m_baseType == Material::StaticClass())
          {
            if (MaterialPtr mr = man->Create<Material>(file))
            {
              if (clicked)
              {
                PropInspectorWindowPtr propInspector = GetApp()->GetPropInspector();
                propInspector->GetMaterialView()->SetSelectedMaterial(mr);
                propInspector->SetActiveView(ViewType::Material);
              }

              info += "File: " + dirEnt.m_fileName + dirEnt.m_ext + "\n";
              textureRepFn(mr->GetDiffuseTextureVal());
            }
          }

          if (man->m_baseType == Texture::StaticClass())
          {
            if (TexturePtr t = man->Create<Texture>(file))
            {
              textureRepFn(t);
            }
          }

          if (man->m_baseType->IsSublcassOf(Mesh::StaticClass()))
          {
            if (MeshPtr mesh = man->Create<Mesh>(file))
            {
              if (clicked)
              {
                GetApp()->GetPropInspector()->SetMeshView(mesh);
              }

              info += "File: " + dirEnt.m_fileName + dirEnt.m_ext + "\n";
              info += "Vertex Count: " + std::to_string(mesh->m_vertexCount) + "\n";
              info += "Index Count: " + std::to_string(mesh->m_indexCount) + "\n";
              if (mesh->m_faces.size())
              {
                info += "Face Count: " + std::to_string(mesh->m_faces.size()) + "\n";
              }
            }
          }
        }
      }

      if (fileExist && info != "")
      {
        UI::HelpMarker(TKLoc + file, info.c_str(), 0.1f);
      }

      return pressed;
    }

    void View::DropSubZone(const String& title,
                           uint64 fallbackIcon,
                           const String& file,
                           std::function<void(const DirectoryEntry& entry)> dropAction,
                           bool isEditable)
    {
      bool isOpen = ImGui::TreeNodeEx(title.c_str());
      if (isOpen)
      {
        DropZone(fallbackIcon, file, dropAction, "", isEditable);
        ImGui::TreePop();
      }
    }

  } // namespace Editor
} // namespace ToolKit