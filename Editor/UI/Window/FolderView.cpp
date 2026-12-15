/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "AnimationView.h"
#include "App.h"
#include "ConsoleWindow.h"
#include "EditorScene.h"
#include "FolderWindow.h"
#include "MaterialView.h"
#include "PopupWindows.h"
#include "PropInspectorWindow.h"
#include "SkeletonView.h"

#include <Animation.h>
#include <Material.h>
#include <Mesh.h>
#include <Skeleton.h>

#include <algorithm>

namespace ToolKit
{
  namespace Editor
  {

    FolderView::FolderView() { CreateItemActions(); }

    FolderView::~FolderView() {}

    FolderView::FolderView(class FolderWindow* parent) : FolderView() { m_parent = parent; }

    // File operation state shared by every asset browser. The drag payload is process wide
    // because a file can be dragged out of a folder view into a viewport, so these cannot be
    // FolderView members.
    //
    // g_selectedFiles and g_coppiedFiles hold DirectoryEntry* into the m_entries of a FolderView
    // owned by a FolderWindow. They are raw pointers, so they must never outlive that storage:
    // FolderWindow::~FolderWindow calls ReleaseFileOperationState() to guarantee that.
    static FileDragData g_fileDragData {};
    static std::vector<DirectoryEntry*> g_selectedFiles {};
    static std::vector<DirectoryEntry*> g_coppiedFiles {};
    static bool g_carryingFiles = false;
    static bool g_copyingFiles = false, g_cuttingFiles = false;

    FolderView* g_dragBeginView = nullptr;

    const FileDragData& FolderView::GetFileDragData() { return g_fileDragData; }

    /**
     * Whether an entry can be moved into the layer a destination lives in, filling reason with the
     * refusal. A folder carries whatever the user keeps in it and an untyped file has no layer, so
     * both are always movable.
     */
    static bool CanMoveEntry(const DirectoryEntry& entry, const String& dstLayer, String* reason)
    {
      if (entry.m_isDirectory)
      {
        return true;
      }

      const StringArray layers = GetResourceLayers(entry.m_ext);
      if (layers.empty())
      {
        return true;
      }

      if (!dstLayer.empty() && std::find(layers.begin(), layers.end(), dstLayer) != layers.end())
      {
        return true;
      }

      if (reason != nullptr)
      {
        String allowed;
        for (size_t i = 0; i < layers.size(); ++i)
        {
          allowed += layers[i];
          if (i + 1 < layers.size())
          {
            allowed += " or ";
          }
        }

        *reason = Format("%s can only be moved to %s.", entry.m_fileName.c_str(), allowed.c_str());
      }

      return false;
    }

    /** Whether every entry of the current drag can be moved to dst, filling reason when it cannot. */
    static bool CanMoveDraggedEntries(const String& dst, String* reason)
    {
      const String dstLayer = GetResourceLayer(dst);
      for (int i = 0; i < g_fileDragData.NumFiles; ++i)
      {
        if (!CanMoveEntry(*g_fileDragData.Entries[i], dstLayer, reason))
        {
          return false;
        }
      }

      return true;
    }

    void FolderView::ReleaseFileOperationState()
    {
      g_fileDragData  = FileDragData {};
      g_carryingFiles = false;
      g_copyingFiles  = false;
      g_cuttingFiles  = false;
      g_dragBeginView = nullptr;
      g_selectedFiles.clear();
      g_coppiedFiles.clear();
    }

    /** Thumbnail size, shared by every view. */
    static float g_thumbnailZoom = 0.0f;

    void FolderView::DrawSearchBar()
    {
      // Handle Item Icon size.
      ImGuiIO io           = ImGui::GetIO();
      float delta          = io.MouseWheel;

      // The zoom is clamped below, which also gives it its initial value.
      float& thumbnailZoom = g_thumbnailZoom;

      // Zoom in and out
      if (io.KeyCtrl && ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows))
      {
        thumbnailZoom += delta * 10.0f;
      }

      // Clamp icon size
      if (thumbnailZoom < m_thumbnailMaxZoom / 6.f)
      {
        thumbnailZoom = m_thumbnailMaxZoom / 6.f;
      }
      if (thumbnailZoom > m_thumbnailMaxZoom)
      {
        thumbnailZoom = m_thumbnailMaxZoom;
      }
      m_iconSize = Vec2(thumbnailZoom);

      ImGui::BeginTable("##FilterZoom", 5, ImGuiTableFlags_SizingFixedFit);

      ImGui::TableSetupColumn("##flt", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("##zoom");
      ImGui::TableSetupColumn("##tglzoom");

      ImGui::TableNextRow();
      ImGui::TableNextColumn();

      // Handle searchbar
      ImGui::PushItemWidth(-1);
      ImGui::InputTextWithHint(" Search", "Search", &m_filter);
      ImGui::PopItemWidth();

      // Zoom.
      ImGui::TableNextColumn();
      ImGui::Text("%.0f%%", GetThumbnailZoomPercent(thumbnailZoom));

      // Zoom toggle button
      ImGui::TableNextColumn();
      if (UI::ImageButton("##zoom", Convert2ImGuiTexture(UI::m_viewZoomIcon), ImVec2(20.0f, 20.0f)))
      {
        // Toggle zoom
        if (thumbnailZoom == m_thumbnailMaxZoom)
        {
          // Small
          thumbnailZoom = m_thumbnailMaxZoom / 6.f;
        }
        // (7/12 ~ 0.5833)
        else if (thumbnailZoom >= m_thumbnailMaxZoom * 0.5833f)
        {
          // Big
          thumbnailZoom = m_thumbnailMaxZoom;
        }
        else if (thumbnailZoom >= m_thumbnailMaxZoom / 6.f)
        {
          // Medium
          thumbnailZoom = m_thumbnailMaxZoom * 0.5833f; // (7/12 ~ 0.5833)
        }
      }
      UI::HelpMarker(TKLoc, "Ctrl + mouse scroll to adjust thumbnail size.");

      ImGui::TableNextColumn();
      if (UI::ImageButton("##disk", Convert2ImGuiTexture(UI::m_diskDriveIcon), ImVec2(20.0f, 20.0f)))
      {
        GetApp()->SaveAllResources();
      }
      UI::HelpMarker(TKLoc, "Saves all resources.");

      ImGui::EndTable();
    }

    void FolderView::PasteFiles(const String& path)
    {
      bool pastedDirectory = false;

      for (size_t i = 0ull; i < g_coppiedFiles.size(); ++i)
      {
        DirectoryEntry* entry = g_coppiedFiles[i];
        String src            = entry->GetFullPath();

        // A group view's own path is empty: the file goes to the group's folder for its type.
        String folder         = path;
        if (m_isGroupView && path.empty())
        {
          String refusal;
          folder = GetGroupTarget(*entry, &refusal);
          if (folder.empty())
          {
            TK_ERR("Paste refused: %s", refusal.c_str());
            GetApp()->SetStatusMsg(g_statusFailed);
            continue;
          }

          std::error_code dirEc;
          std::filesystem::create_directories(folder, dirEc);
        }

        String dst       = ConcatPaths({folder, entry->m_fileName + entry->m_ext});

        pastedDirectory |= entry->m_isDirectory;

        if (g_copyingFiles)
        {
          std::error_code err;
          std::filesystem::copy(src, dst, err);
          if (err)
          {
            TK_ERR("Copy failed: %s", err.message().c_str());
            GetApp()->SetStatusMsg(g_statusFailed);
          }
        }
        else if (g_cuttingFiles)
        {
          // move file to its new position
          if (std::rename(src.c_str(), dst.c_str()))
          {
            TK_ERR("File cut & paste failed!");
            GetApp()->SetStatusMsg(g_statusFailed);
          }
        }
      }
      g_copyingFiles = g_cuttingFiles = false;
      g_coppiedFiles.clear();

      // A paste can land in another asset browser than the one that cut or copied, and a pasted
      // folder adds a whole branch to the hierarchy of every tree.
      // Pasting into a group can create the group's folder in a resource folder that had none.
      FolderWindow::RefreshAllAssetBrowsers(pastedDirectory || (m_isGroupView && path.empty()));
    }

    void FolderView::HandleCopyPasteDelete()
    {
      bool ctrlDown = ImGui::IsKeyDown(ImGuiKey_LeftCtrl);
      if (ctrlDown && ImGui::IsKeyPressed(ImGuiKey_C))
      {
        g_dragBeginView = this;
        g_copyingFiles  = true;
        g_coppiedFiles  = g_selectedFiles;
      }

      if (ctrlDown && ImGui::IsKeyPressed(ImGuiKey_X))
      {
        g_dragBeginView = this;
        g_cuttingFiles  = true;
        g_coppiedFiles  = g_selectedFiles;
      }

      if (ImGui::IsKeyPressed(ImGuiKey_Delete))
      {
        for (DirectoryEntry* entry : g_selectedFiles)
        {
          DeleteEntry(entry);
        }

        g_selectedFiles.clear();
      }

      if (ImGui::IsKeyPressed(ImGuiKey_V) && g_dragBeginView != nullptr &&
          g_dragBeginView != this) // be sure we are not dropping to same file
      {
        PasteFiles(m_path);
      }
    }

    void FolderView::DeleteEntry(DirectoryEntry* entry)
    {
      const String path = entry->GetFullPath();
      if (!CheckFile(path))
      {
        return;
      }

      // A directory goes away with its content, a file is dropped from the resource manager
      // that owns it first. Both removals use the error_code overload: the throwing
      // std::filesystem::remove() aborted the editor with "Directory not empty" as soon as
      // Delete was pressed on a folder that had content, which is exactly what the key path
      // used to call.
      if (entry->m_isDirectory)
      {
        RemoveFolder(path);
      }
      else
      {
        if (ResourceManager* rm = entry->GetManager())
        {
          rm->Remove(path);
        }

        std::error_code ec;
        std::filesystem::remove(path, ec);
        if (ec)
        {
          TK_ERR("Delete failed for \"%s\": %s", path.c_str(), ec.message().c_str());
          GetApp()->SetStatusMsg(g_statusFailed);
        }
      }

      // Folders can be added and removed outside of the editor, so the hierarchies of every
      // asset browser are rebuilt from the file system.
      FolderWindow::RefreshAllAssetBrowsers(entry->m_isDirectory);
    }

    int FolderView::SelectFolder(FolderWindow* parent, const String& path)
    {
      // The views of the folders leading to the target are created with it, the tab bar lists them.
      int selected = parent->GetOrCreateView(path) != nullptr ? parent->Exist(path) : -1;
      parent->SetActiveView(selected);

      return selected;
    }

    void FolderView::SelectFilesInRange(int a, int b)
    {
      // return if folders same or indices invalid
      if (a >= m_entries.size() || b >= m_entries.size() || a < 0 || b < 0 ||
          m_entries[a].GetFullPath() == m_entries[b].GetFullPath())
      {
        return;
      }

      // swap if a is grater than b.
      // we want a to be smaller bacause of for loop
      if (a > b)
      {
        std::swap(a, b);
      }

      for (int i = a; i <= b; i++)
      {
        if (!contains(g_selectedFiles, m_entries.data() + i))
        {
          g_selectedFiles.push_back(m_entries.data() + i);
        }
      }
    }

    void FolderView::DetermineAndSetBackgroundColor(bool isSelected, int i)
    {
      ImVec4 hoverColor     = ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered);
      ImVec4 buttonColor    = ImGui::GetStyleColorVec4(ImGuiCol_Button);

      bool copyingOrCutting = contains(g_coppiedFiles, m_entries.data() + i);

      // determinate background color of the file
      // cutting files will shown red,
      // coppying files will shown orange,
      // selected files will shown as blue
      if (copyingOrCutting)
      {
        if (g_cuttingFiles)
        {
          buttonColor = ImVec4(0.72f, 0.2f, 0.2f, 0.82f);
          hoverColor  = ImVec4(0.51f, 0.1f, 0.1f, 0.81f);
        }
        else if (g_copyingFiles)
        {
          buttonColor = ImVec4(0.72f, 0.72f, 0.2f, 0.82f);
          hoverColor  = ImVec4(0.51f, 0.51f, 0.1f, 0.81f);
        }
      }
      else if (isSelected == true)
      {
        buttonColor = ImVec4(0.3f, 0.4f, 0.7f, 0.5f);
        hoverColor  = ImVec4(0.4f, 0.5f, 0.8f, 1.0f);
      }

      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hoverColor);
      ImGui::PushStyleColor(ImGuiCol_Button, buttonColor);
    }

    void FolderView::Show(const String& tabLabel)
    {
      ImGuiTabItemFlags flags = m_active ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;

      // The id comes from the path: two folders of the same name (the Meshes of the project and of
      // the engine, Meshes/city and Textures/city) are different tabs.
      const String label      = (tabLabel.empty() ? m_folder : tabLabel) + "###" + (m_isGroupView ? "##group" : m_path);
      const bool open         = ImGui::BeginTabItem(label.c_str(), nullptr, flags);

      // ImGui queues the focus of a clicked tab and applies it on the next frame, so the click is
      // read here, where the tab item exists, and kept for the frame the tab comes up selected.
      const bool clicked      = ImGui::IsItemClicked();
      const bool clickedTab   = clicked || m_clicked;
      m_clicked               = clicked;

      if (open)
      {
        if (!m_active) // If this view is not active and imgui try to show it,
        {
          // ImGui hands out a tab's contents on its own as well: the first tab of a tab bar that
          // has just appeared is shown for one frame, and a bar that was rebuilt picks a tab again.
          // Reading that as a click moved the active folder to the resources root the first time
          // the window was drawn, which threw away the folder the browser had been restored to.
          // Only a click moves the active folder.
          if (clickedTab)
          {
            m_parent->SetActiveView(this);
          }
          else
          {
            m_visible = false;
            ImGui::EndTabItem();
            return;
          }
        }

        m_visible = true;

        DrawSearchBar();

        if (m_dirty)
        {
          Iterate();
          m_dirty = false;
        }

        // Item dropped to tab.
        MoveTo(m_path);

        // Start drawing folder items.
        const float footerHeightReserve = ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeightWithSpacing();
        ImGui::BeginChild("##Content");

        HandleCopyPasteDelete();

        if (m_entries.empty())
        {
          // Handle context menu based on path / content type of the folder.
          ShowContextMenu();

          // An empty folder still has to take a drop: returning here without it left no way to
          // move a file back into the folder it was dragged out of, because the view it came from
          // was empty by then.
          HandleDropOnBackground(false);

          ImGui::EndChild();
          ImGui::EndTabItem();
          return;
        }

        bool anyButtonClicked = DrawItems();

        // Mouse released on an empty position of this view. The carrying flag is process wide and
        // this block runs for every view that draws, so without the hover test the files went to
        // whichever asset browser happened to draw first instead of the one under the pointer:
        // dragging from the second browser to the first worked, the other direction silently
        // renamed the files into their own folder. AllowWhenBlockedByActiveItem is required
        // because the dragged item is the active one while the drop happens.
        HandleDropOnBackground(anyButtonClicked);

        ImGui::EndChild();

        ImGui::EndTabItem();
      }
    }

    bool FolderView::DrawItems()
    {
      m_iconSize            = Vec2(glm::max(g_thumbnailZoom, m_thumbnailMaxZoom / 6.f));

      bool anyButtonClicked = false;
      bool lineOpen         = false;
      // Draw folder items.
      for (int i = 0; i < (int) m_entries.size(); i++)
      {
        // Prepare Item Icon.
        ImGuiStyle& style      = ImGui::GetStyle();
        float visX2            = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;

        DirectoryEntry& dirEnt = m_entries[i];

        if (m_filter.size() > 0 && !Utf8CaseInsensitiveSearch(dirEnt.GetDisplayName(), m_filter))
        {
          continue;
        }

        bool flipRenderTarget = false;
        uint64 iconId         = EditorImGuiTextureCache::Acquire(UI::m_fileIcon);

        std::unordered_map<String, uint64> extensionIconMap {
            {SCENE,    EditorImGuiTextureCache::Acquire(UI::m_worldIcon)},
            {LAYER,    EditorImGuiTextureCache::Acquire(UI::m_worldIcon)},
            {ANIM,     EditorImGuiTextureCache::Acquire(UI::m_clipIcon) },
            {WAW,      EditorImGuiTextureCache::Acquire(UI::m_audioIcon)},
            {MP3,      EditorImGuiTextureCache::Acquire(UI::m_audioIcon)},
            {SHADER,   EditorImGuiTextureCache::Acquire(UI::m_codeIcon) },
            {LAYER,    EditorImGuiTextureCache::Acquire(UI::m_worldIcon)},
            {SKELETON, EditorImGuiTextureCache::Acquire(UI::m_boneIcon) }
        };

        static std::unordered_set<String>
            thumbExtensions {PNG, JPG, JPEG, TGA, BMP, PSD, HDR, KTX2, MESH, SKINMESH, MATERIAL, WAW, MP3};

        if (dirEnt.m_isDirectory)
        {
          iconId = EditorImGuiTextureCache::Acquire(UI::m_folderIcon);
        }
        else if (extensionIconMap.count(dirEnt.m_ext) > 0)
        {
          iconId = extensionIconMap[dirEnt.m_ext];
        }
        else if (thumbExtensions.count(dirEnt.m_ext) > 0)
        {
          if (GetThumbnailManager()->TryGetThumbnail(iconId, dirEnt))
          {
            flipRenderTarget = true;
          }
          else
          {
            iconId = EditorImGuiTextureCache::Acquire(UI::m_imageIcon);
          }
        }
        else if (m_onlyNativeTypes)
        {
          continue;
        }

        ImGui::PushID(i);
        ImGui::BeginGroup();

        DirectoryEntry* entryPtr = m_entries.data() + i;

        bool isSelected          = contains(g_selectedFiles, entryPtr);
        // this function will push color. we are popping it down below this if block.
        DetermineAndSetBackgroundColor(isSelected, i);

        // Draw Item Icon.
        char iconChId[32];
        snprintf(iconChId, sizeof(iconChId), "##%llu", (unsigned long long) iconId);
        if (UI::ImageButton(iconChId, ConvertUIntImGuiTexture(iconId), m_iconSize, flipRenderTarget))
        {
          anyButtonClicked |= true;
          bool shiftDown    = ImGui::IsKeyDown(ImGuiKey_LeftShift);
          bool ctrlDown     = ImGui::IsKeyDown(ImGuiKey_LeftCtrl);
          // handle multi selection and input
          if (!shiftDown && !ctrlDown)
          {
            // this means not multi selecting so select only this.
            g_selectedFiles.clear();
            g_selectedFiles.push_back(entryPtr);
          }
          else if (ctrlDown && isSelected)
          {
            erase_if(g_selectedFiles, [entryPtr](DirectoryEntry* other) -> bool { return other == entryPtr; });
          }
          else if (shiftDown && m_lastClickedEntryIdx != -1)
          {
            SelectFilesInRange(m_lastClickedEntryIdx, i);
          }
          else
          {
            g_selectedFiles.push_back(entryPtr);
          }

          m_lastClickedEntryIdx = i;
        }

        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
          if (ResourceManager* rm = dirEnt.GetManager())
          {
            if (rm->m_baseType == Material::StaticClass())
            {
              MaterialPtr mat                  = rm->Create<Material>(dirEnt.GetFullPath());
              MaterialWindowPtr materialWindow = MakeNewPtr<MaterialWindow>();
              materialWindow->SetMaterial(mat);
              materialWindow->AddToUI();
            }
            else if (rm->m_baseType == Mesh::StaticClass())
            {
              GetApp()->GetPropInspector()->SetMeshView(rm->Create<Mesh>(dirEnt.GetFullPath()));
            }
            else if (rm->m_baseType == SkinMesh::StaticClass())
            {
              GetApp()->GetPropInspector()->SetMeshView(rm->Create<SkinMesh>(dirEnt.GetFullPath()));
            }
            else if (rm->m_baseType == Skeleton::StaticClass())
            {
              SkeletonPtr skeleton             = rm->Create<Skeleton>(dirEnt.GetFullPath());
              SkeletonWindowPtr skeletonWindow = MakeNewPtr<SkeletonWindow>();
              skeletonWindow->SetSkeleton(skeleton);
              skeletonWindow->AddToUI();
            }
            else if (rm->m_baseType == Animation::StaticClass())
            {
              AnimationPtr anim             = rm->Create<Animation>(dirEnt.GetFullPath());
              AnimationWindowPtr animWindow = MakeNewPtr<AnimationWindow>();
              animWindow->SetAnimation(anim);
              animWindow->AddToUI();
            }
          }
        }

        // pop colors that comming from DeterminateAndSetBackgroundColor
        // function
        ImGui::PopStyleColor(2);

        // Handle context menu.
        ShowContextMenu(&dirEnt);

        // Handle if item is directory.
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
          if (ImGui::IsItemHovered() && dirEnt.m_isDirectory && m_parent != nullptr)
          {
            String path = ConcatPaths({dirEnt.m_rootPath, dirEnt.m_fileName});
            SelectFolder(m_parent, path);
          }
        }

        // Handle mouse hover tips.
        // An entry shown under another name tells where it really is.
        String fullName = dirEnt.m_displayName.empty() ? dirEnt.m_fileName + dirEnt.m_ext
                                                       : GetRelativeResourcePath(dirEnt.GetFullPath());
        UI::HelpMarker(TKLoc + fullName, fullName.c_str());

        // Handle drag - drop to scene / inspector.
        if (!dirEnt.m_isDirectory)
        {
          ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

          if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
          {
            // if the file that we are holding is not selected
            if (!isSelected)
            {
              // add to selection
              g_selectedFiles.push_back(&dirEnt);
            }
            g_fileDragData.Entries  = g_selectedFiles.data();
            g_fileDragData.NumFiles = (int) g_selectedFiles.size();
            g_dragBeginView         = this;
            g_carryingFiles         = true;

            ImGui::SetDragDropPayload("BrowserDragZone", &g_fileDragData, sizeof(FileDragData));

            char iconChId[16];
            snprintf(iconChId, sizeof(iconChId), "##dragIcon%d", i);
            UI::ImageButton(iconChId, ConvertUIntImGuiTexture(iconId), m_iconSize);
            ImGui::EndDragDropSource();
          }
          ImGui::PopStyleColor();
        }

        // Make directories drop target for resources.
        if (dirEnt.m_isDirectory)
        {
          MoveTo(ConcatPaths({dirEnt.m_rootPath, dirEnt.m_fileName}));
        }

        // Handle Item sub text.
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + m_iconSize.x);
        ImGui::TextWrapped("%s", dirEnt.GetDisplayName().c_str());

        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::PopID();

        // Handle next column / row.
        float lastBtnX2 = ImGui::GetItemRectMax().x;
        float nextBtnX2 = lastBtnX2 + style.ItemSpacing.x + m_iconSize.x;
        lineOpen        = nextBtnX2 < visX2;
        if (lineOpen)
        {
          ImGui::SameLine();
        }
      } // Tab item handling ends(for loop).

      // Close the row the last item left open, so whatever comes next starts on its own line.
      if (lineOpen)
      {
        ImGui::NewLine();
      }

      return anyButtonClicked;
    }

    /**
     * Handles a drop on the background of this view, and the feedback for a payload it cannot take.
     *
     * The carrying flag is process wide and this runs for every view that draws, so without the
     * hover test the files went to whichever asset browser happened to draw first instead of the one
     * under the pointer. AllowWhenBlockedByActiveItem is required because the dragged item is the
     * active one while the drop happens.
     *
     * Called with anyButtonClicked false from the empty folder path as well: a folder the user just
     * dragged the last file out of has to accept it back.
     */
    void FolderView::HandleDropOnBackground(bool anyButtonClicked)
    {
      if (!ReleaseFinishedDrag())
      {
        return;
      }

      const ImGuiHoveredFlags hoverFlags =
          ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem;

      const bool carrying = g_carryingFiles;
      const bool hovered  = ImGui::IsWindowHovered(hoverFlags);
      const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);

      String refusal;
      const bool acceptable = CanTakeDraggedEntries(m_path, &refusal);

      // A destination that cannot take the payload is marked red while the pointer is over it, so a
      // refused drop is visible before the button comes up. No text here: the reason is reported
      // through the console and the status bar when the drop is attempted.
      if (carrying && hovered && !acceptable)
      {
        const ImVec2 min  = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        const ImVec2 max  = ImVec2(min.x + size.x, min.y + size.y);

        ImGui::GetForegroundDrawList()->AddRect(min, max, IM_COL32(226, 74, 74, 255), 6.0f, 0, 2.5f);
      }

      if (released && hovered)
      {
        if (!acceptable)
        {
          // Refused: the folder the engine cannot resolve the asset from stays unreachable, and the
          // reason goes to the console and the status bar.
          TK_ERR("Move refused: %s", refusal.c_str());
          GetApp()->SetStatusMsg(g_statusFailed);
        }
        else if (!anyButtonClicked && carrying)
        {
          DropFiles(m_path);
        }
      }
    }

    bool FolderView::ReleaseFinishedDrag()
    {
      // ImGui owns the payload lifecycle, so the drag ends when ImGui says it does. The old code
      // cleared the carrying flag on the mouse release for every view that drew, which let the
      // first one to draw cancel the drop before the view under the pointer could take it.
      const ImGuiPayload* drag = ImGui::GetDragDropPayload();
      if (drag != nullptr && drag->IsDataType("BrowserDragZone"))
      {
        return true;
      }

      const ImGuiHoveredFlags hoverFlags =
          ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem;

      const bool hovered  = ImGui::IsWindowHovered(hoverFlags);
      const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);

      // The selection and the drag data are released here, once the payload is gone, and not on
      // the release frame: the payload points into g_selectedFiles and the viewport reads it when
      // the drop lands there. Freeing it on the release frame handed the viewport a stale entry.
      const bool carried  = g_carryingFiles;
      g_carryingFiles     = false;
      g_dragBeginView     = nullptr;
      g_fileDragData      = FileDragData {};

      if ((carried || (released && hovered)) && !ImGui::IsKeyDown(ImGuiKey_LeftShift) &&
          !ImGui::IsKeyDown(ImGuiKey_LeftCtrl))
      {
        g_selectedFiles.clear();
      }

      return false;
    }

    bool FolderView::CanTakeDraggedEntries(const String& dst, String* reason) const
    {
      if (!(m_isGroupView && dst.empty()))
      {
        return CanMoveDraggedEntries(dst, reason);
      }

      for (int i = 0; i < g_fileDragData.NumFiles; ++i)
      {
        if (GetGroupTarget(*g_fileDragData.Entries[i], reason).empty())
        {
          return false;
        }
      }

      return true;
    }

    void FolderView::SetGroup(const String& name,
                              const String& groupPath,
                              const std::vector<std::pair<String, String>>& folders)
    {
      m_isGroupView  = true;
      m_groupPath    = groupPath;
      m_groupFolders = folders;

      // No folder of its own: an empty path is what tells the paste and drop code to route by type,
      // and it never matches the path of a real folder view.
      m_path.clear();
      m_folder              = name;

      m_lastClickedEntryIdx = -1;
      IterateGroup();
    }

    bool FolderView::IsGroupView() const { return m_isGroupView; }

    const String& FolderView::GetGroupPath() const { return m_groupPath; }

    String FolderView::GetGroupTarget(const DirectoryEntry& entry, String* reason) const
    {
      const StringArray layers = entry.m_isDirectory ? StringArray() : GetResourceLayers(entry.m_ext);
      if (layers.empty())
      {
        if (reason != nullptr)
        {
          *reason = Format("%s has no resource folder to go to, open one of the group's folders for it.",
                           entry.GetDisplayName().c_str());
        }

        return String();
      }

      // The first layer is where the importer writes the type (a scene goes to Scenes, not Prefabs).
      const String layerPath = ConcatPaths({ToAbsolutePath(ResourcePath()), layers.front()});
      return m_groupPath.empty() ? layerPath : ConcatPaths({layerPath, m_groupPath});
    }

    void FolderView::IterateGroup()
    {
      m_entries.clear();

      for (const std::pair<String, String>& folder : m_groupFolders)
      {
        std::error_code ec;
        if (!std::filesystem::is_directory(folder.second, ec) || ec)
        {
          continue;
        }

        const size_t lastSep = folder.second.find_last_of(GetPathSeparator());
        if (lastSep == String::npos)
        {
          continue;
        }

        DirectoryEntry entry;
        entry.m_isDirectory = true;
        entry.m_rootPath    = folder.second.substr(0, lastSep);
        entry.m_fileName    = folder.second.substr(lastSep + 1);
        entry.m_displayName = folder.first;
        m_entries.push_back(entry);
      }
    }

    bool FolderView::RemoveFolder(const String& path)
    {
      std::error_code iterEc;
      for (auto it = std::filesystem::recursive_directory_iterator(path, iterEc);
           !iterEc && it != std::filesystem::recursive_directory_iterator();
           it.increment(iterEc))
      {
        std::error_code entEc;
        if (!it->is_regular_file(entEc) || entEc)
        {
          continue;
        }

        DirectoryEntry entry(NormalizePath(PathToString(it->path())));
        if (ResourceManager* rm = entry.GetManager())
        {
          rm->Remove(entry.GetFullPath());
        }
      }

      std::error_code ec;
      std::filesystem::remove_all(path, ec);
      if (ec)
      {
        TK_ERR("Delete failed for \"%s\": %s", path.c_str(), ec.message().c_str());
        GetApp()->SetStatusMsg(g_statusFailed);
        return false;
      }

      return true;
    }

    void FolderView::SetDirty() { m_dirty = true; }

    void FolderView::SetPath(const String& path)
    {
      m_path = path;
      StringArray splits;
      Split(path, GetPathSeparatorAsStr(), splits);
      m_folder = splits.back();
    }

    const String& FolderView::GetPath() const { return m_path; }

    String FolderView::GetRoot() const
    {
      String root;
      String searchStr   = "Resources" + GetPathSeparatorAsStr();
      size_t resourceLoc = m_path.find(searchStr);
      if (resourceLoc != String::npos)
      {
        resourceLoc += searchStr.length();
        root         = m_path.substr(0, resourceLoc);
        resourceLoc  = m_path.find(GetPathSeparator(), resourceLoc);
        root         = m_path.substr(0, resourceLoc);
      }

      // The resources folder itself is a root, there is no folder one level
      // under Resources that could be returned for it.
      if (root.empty())
      {
        root = m_path;
      }

      return root;
    }

    void FolderView::Iterate()
    {
      if (m_isGroupView)
      {
        IterateGroup();
        return;
      }

      // Temporary vectors that holds DirectoryEntries.
      std::vector<DirectoryEntry> tempDirs;
      std::vector<DirectoryEntry> tempFiles;

      m_entries.clear();

      // Guard: directory_iterator throws std::filesystem::filesystem_error if the
      // path is missing/not a directory. The path can be invalid when the workspace
      // root is misconfigured (e.g. wrong case on a case-sensitive FS), so validate
      // first and bail out cleanly with a log instead of crashing the editor.
      std::error_code pathEc;
      if (!std::filesystem::is_directory(m_path, pathEc) || pathEc)
      {
        TK_ERR("FolderView::Iterate: '%s' is not a directory (%s).",
               m_path.c_str(),
               pathEc ? pathEc.message().c_str() : "path missing");
        return;
      }

      // Non-throwing iterator: an unreadable entry (e.g. broken symlink, perm
      // denied) yields error_code set and e == end(), so we simply skip it.
      std::error_code iterEc;
      for (auto it = std::filesystem::directory_iterator(m_path, iterEc); !iterEc && it != std::filesystem::end(it);
           it.increment(iterEc))
      {
        const std::filesystem::directory_entry& e = *it;

        DirectoryEntry de;
        std::error_code entEc;
        de.m_isDirectory = e.is_directory(entEc);
        if (entEc)
        {
          continue;
        }
        de.m_rootPath = NormalizePath(PathToString(e.path().parent_path()));
        de.m_fileName = PathToString(e.path().stem());
        de.m_ext      = PathToString(e.path().filename().extension());

        // Do not show hidden files
        if (de.m_fileName.size() > 1 && de.m_fileName[0] == '.')
        {
          continue;
        }
        if (de.m_isDirectory)
        {
          tempDirs.push_back(de);
        }
        else
        {
          tempFiles.push_back(de);
        }
      }
      if (iterEc)
      {
        TK_ERR("FolderView::Iterate: failed to iterate '%s': %s", m_path.c_str(), iterEc.message().c_str());
      }

      // Folder first, files next
      for (int i = 0; i < (int) tempDirs.size(); i++)
      {
        m_entries.push_back(tempDirs[i]);
      }

      for (int i = 0; i < (int) tempFiles.size(); i++)
      {
        m_entries.push_back(tempFiles[i]);
      }
    }

    int FolderView::Exist(const String& file, const String& ext)
    {
      for (int i = 0; i < (int) m_entries.size(); i++)
      {
        if (m_entries[i].m_fileName == file && m_entries[i].m_ext == ext)
        {
          return i;
        }
      }

      return -1;
    }

    bool FolderView::IsMultiSelecting()
    {
      bool shiftDown = ImGui::IsKeyDown(ImGuiKey_LeftShift);
      bool ctrlDown  = ImGui::IsKeyDown(ImGuiKey_LeftCtrl);
      return shiftDown || ctrlDown;
    }

    void FolderView::ShowContextMenu(DirectoryEntry* entry)
    {
      StringArray commands;
      String path = m_path + GetPathSeparatorAsStr();

      if (ImGui::IsKeyPressed(ImGuiKey_Escape))
      {
        g_selectedFiles.clear();
        g_coppiedFiles.clear();
        g_dragBeginView = nullptr;
        g_carryingFiles = g_copyingFiles = g_cuttingFiles = false;
      }

      if (path.find(MaterialPath("")) != String::npos)
      {
        commands.push_back("Material/Create");
      }
      else if (path.find(ScenePath("")) != String::npos)
      {
        commands.push_back("Scene/Create");
      }
      else if (path.find(PrefabPath("")) != String::npos)
      {
        commands.push_back("Scene/Create");
      }
      else if (path.find(LayerPath("")) != String::npos)
      {
        commands.push_back("Layer/Create");
      }

      if (ImGui::BeginPopupContextItem())
      {
        bool isSelected = contains(g_selectedFiles, entry);

        if (IsMultiSelecting())
        {
          g_selectedFiles.push_back(entry);
        }
        else if (!isSelected)
        {
          // if not multiselecting clear all selected files and push this
          g_selectedFiles.clear();
          g_selectedFiles.push_back(entry);
        }

        m_itemActions["FileSystem/Cut"](entry, this);
        m_itemActions["FileSystem/Copy"](entry, this);
        // A group's folder is one of several with the same name, duplicating or renaming it alone
        // would take it out of the group.
        if (!m_isGroupView)
        {
          m_itemActions["FileSystem/Duplicate"](entry, this);
        }
        m_itemActions["FileSystem/Delete"](entry, this);
        if (!m_isGroupView)
        {
          m_itemActions["FileSystem/Rename"](entry, this);
        }

        ImGui::EndPopup();
      }

      if (ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
      {
        for (const String& cmd : commands)
        {
          m_itemActions[cmd](entry, this);
        }
        if (g_copyingFiles || g_cuttingFiles)
        {
          m_itemActions["FileSystem/Paste"](nullptr, this);
        }
        // A group view has no folder of its own to create a folder in or to open.
        if (!m_isGroupView)
        {
          m_itemActions["FileSystem/MakeDir"](nullptr, this);
        }
        m_itemActions["Refresh"](nullptr, this);
        if (!m_isGroupView)
        {
          m_itemActions["FileSystem/Show In Explorer"](nullptr, this);
        }

        ImGui::EndPopup();
      }
    }

    void FolderView::Refresh() { m_dirty = true; }

    float FolderView::GetThumbnailZoomPercent(float thumbnailZoom)
    {
      float percent = (thumbnailZoom * 0.36f) - 8.f;
      return percent;
    }

    typedef std::vector<FolderView*> FolderViewRawPtrArray;

    void FolderView::CreateItemActions()
    {
      auto getSameViewsFn = [](FolderView* thisView) -> FolderViewRawPtrArray
      {
        // Always fetch the active view for self.
        FolderViewRawPtrArray list = {};
        for (FolderWindow* folder : GetApp()->GetAssetBrowsers())
        {
          if (FolderView* activeView = folder->GetActiveView())
          {
            if (activeView->GetPath() == thisView->GetPath())
            {
              list.push_back(activeView);
            }
          }
        }

        return list;
      };

      // Copy file path.
      m_itemActions["FileSystem/Show In Explorer"] = [getSameViewsFn](DirectoryEntry* entry,
                                                                      FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("Show In Explorer"))
        {
          GetApp()->m_shellOpenDirFn(views[0]->m_path.c_str());
          ImGui::CloseCurrentPopup();
        }
      };

      // Refresh.
      m_itemActions["Refresh"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("Refresh"))
        {
          for (FolderView* view : views)
          {
            view->m_dirty = true;
          }
          // Folders can be added / removed outside of the editor, so every asset browser
          // reads its content and its hierarchy back from the file system.
          FolderWindow::RefreshAllAssetBrowsers(true);
          ImGui::CloseCurrentPopup();
        }
      };

      // FileSystem/MakeDir.
      m_itemActions["FileSystem/MakeDir"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("MakeDir"))
        {
          StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("New Directory##NwDirName", true);
          inputWnd->m_inputLabel        = "Name";
          inputWnd->m_hint              = "Directory name...";
          inputWnd->m_illegalChars      = {'/', ':', '*', '?', '"', '<', '>', '|', '\\'};

          inputWnd->m_taskFn            = [views, inputWnd](const String& val)
          {
            String file = ConcatPaths({views[0]->m_path, val});
            std::filesystem::create_directories(file);
            for (FolderView* view : views)
            {
              view->m_dirty = true;
            }
            // The directory exists now, add it to the hierarchy of every asset browser.
            FolderWindow::RefreshAllAssetBrowsers(true);
          };
          inputWnd->AddToUI();

          ImGui::CloseCurrentPopup();
        }
      };

      // FileSystem/Rename.
      m_itemActions["FileSystem/Rename"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("Rename"))
        {
          if (ResourceManager* rm = entry->GetManager())
          {
            String oldName;
            String oldFile = entry->GetFullPath();
            DecomposePath(oldFile, nullptr, &oldName, nullptr);

            StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("New Name##NwName", true);
            inputWnd->m_inputVal          = oldName;
            inputWnd->m_inputLabel        = "New Name";
            inputWnd->m_hint              = "New name...";
            inputWnd->AddToUI();

            inputWnd->m_taskFn = [views, oldFile](const String& val)
            {
              String path, ext;
              DecomposePath(oldFile, &path, nullptr, &ext);

              String file = ConcatPaths({path, val + ext});
              if (CheckFile(file))
              {
                GetApp()->GetConsole()->AddLog("Can't rename. A file with the same name exist", LogType::Error);
              }
              else
              {
                std::filesystem::rename(oldFile, file);
                for (FolderView* view : views)
                {
                  view->m_dirty = true;
                }
              }
            };
          }

          ImGui::CloseCurrentPopup();
        }
      };

      // FileSystem/Delete.
      m_itemActions["FileSystem/Delete"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("Delete"))
        {
          // Delete acts on the selection, the same unit the Delete key works on. Right
          // clicking an entry that is not part of the selection removes just that entry.
          if (std::find(g_selectedFiles.begin(), g_selectedFiles.end(), entry) != g_selectedFiles.end())
          {
            std::vector<DirectoryEntry*> selection = g_selectedFiles;
            g_selectedFiles.clear();

            for (DirectoryEntry* selected : selection)
            {
              thisView->DeleteEntry(selected);
            }
          }
          else
          {
            thisView->DeleteEntry(entry);
          }

          ImGui::CloseCurrentPopup();
        }
      };

      // FileSystem/Copy.
      m_itemActions["FileSystem/Duplicate"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("Duplicate"))
        {
          String fullPath = entry->GetFullPath();
          String cpyPath  = CreateIncrementalFileFullPath(fullPath);
          std::filesystem::copy(fullPath, cpyPath);
          FolderWindow::RefreshAllAssetBrowsers(true);

          for (FolderView* view : views)
          {
            view->m_dirty = true;
          }
          ImGui::CloseCurrentPopup();
        }
      };

      m_itemActions["FileSystem/Cut"] = [](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        if (ImGui::MenuItem("Cut"))
        {
          entry->m_cutting = true;
          g_coppiedFiles   = g_selectedFiles;
          g_cuttingFiles   = true;
          ImGui::CloseCurrentPopup();
        }
      };

      m_itemActions["FileSystem/Copy"] = [](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        if (ImGui::MenuItem("Copy"))
        {
          g_coppiedFiles = g_selectedFiles;
          g_copyingFiles = true;
          ImGui::CloseCurrentPopup();
        }
      };

      m_itemActions["FileSystem/Paste"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        if (ImGui::MenuItem("Paste"))
        {
          // PasteFiles refreshes every asset browser itself, and the hierarchies too when it
          // pasted a folder, so there is nothing left to do here.
          thisView->PasteFiles(thisView->m_path);
          ImGui::CloseCurrentPopup();
        }
      };

      auto sceneCreateFn =
          [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView, const String& extention) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::MenuItem("Create"))
        {
          StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("Scene Name##ScnMat", true);
          inputWnd->m_inputVal          = "New Scene";
          inputWnd->m_inputLabel        = "Name";
          inputWnd->m_hint              = "New scene name...";
          inputWnd->AddToUI();

          inputWnd->m_taskFn = [views, extention](const String& val)
          {
            String file = ConcatPaths({views[0]->m_path, val + extention});
            if (CheckFile(file))
            {
              GetApp()->GetConsole()->AddLog("Can't create. A scene with the same name exist", LogType::Error);
            }
            else
            {
              ScenePtr scene = MakeNewPtr<Scene>();
              scene->SetFile(file);
              scene->Save(false);
              for (FolderView* view : views)
              {
                view->m_dirty = true;
              }
            }
          };
          FolderWindow::RefreshAllAssetBrowsers(true);
          ImGui::CloseCurrentPopup();
        }
      };

      // Scene/Create.
      m_itemActions["Scene/Create"] = [sceneCreateFn](DirectoryEntry* entry, FolderView* thisView) -> void
      { sceneCreateFn(entry, thisView, SCENE); };

      // Layer/Create.
      m_itemActions["Layer/Create"] = [sceneCreateFn](DirectoryEntry* entry, FolderView* thisView) -> void
      { sceneCreateFn(entry, thisView, LAYER); };

      // Material/Create.
      m_itemActions["Material/Create"] = [getSameViewsFn](DirectoryEntry* entry, FolderView* thisView) -> void
      {
        FolderViewRawPtrArray views = getSameViewsFn(thisView);
        if (views.size() == 0)
        {
          return;
        }

        if (ImGui::BeginMenu("Create"))
        {
          auto inputWindowFn = [&views, &thisView](int type)
          {
            StringInputWindowPtr inputWnd = MakeNewPtr<StringInputWindow>("Material Name##NwMat", true);
            inputWnd->m_inputVal          = "New Material";
            inputWnd->m_inputLabel        = "Name";
            inputWnd->m_hint              = "New material name";
            inputWnd->AddToUI();

            inputWnd->m_taskFn = [views, type](const String& val)
            {
              String file = ConcatPaths({views[0]->m_path, val + MATERIAL});
              if (CheckFile(file))
              {
                GetApp()->GetConsole()->AddLog("Can't create. A material with the same name exist", LogType::Error);
              }
              else
              {
                MaterialManager* materialManager = GetMaterialManager();
                MaterialPtr material             = nullptr;
                if (type == 0)
                {
                  material = materialManager->GetCopyOfDefaultMaterial();
                }
                else if (type == 1)
                {
                  material = materialManager->GetCopyOfUIMaterial();
                }

                material->m_name = val;
                material->SetFile(file);
                for (FolderView* view : views)
                {
                  view->m_dirty = true;
                }
                material->Save(true);
                materialManager->Manage(material);
              }
            };
            FolderWindow::RefreshAllAssetBrowsers(true);
            ImGui::CloseCurrentPopup();
          };

          if (ImGui::MenuItem("PBR Material"))
          {
            inputWindowFn(0);
          }

          if (ImGui::MenuItem("UI Material"))
          {
            inputWindowFn(1);
          }
          ImGui::EndMenu();
        }
      };
    }

    void FolderView::DropFiles(const String& dst)
    {
      bool moved         = false;
      bool movedDir      = false;

      // A group view's own path is empty: every entry goes to the group's folder for its type.
      const bool toGroup = m_isGroupView && dst.empty();

      for (int i = 0; i < g_fileDragData.NumFiles; ++i)
      {
        DirectoryEntry& entry = *g_fileDragData.Entries[i];
        if (!CheckFile(entry.GetFullPath()))
        {
          TK_WRN("Move skipped: \"%s\" is not there anymore.", GetRelativeResourcePath(entry.GetFullPath()).c_str());
          continue;
        }

        String target = dst;
        if (toGroup)
        {
          String refusal;
          target = GetGroupTarget(entry, &refusal);
          if (target.empty())
          {
            TK_WRN("Move refused: %s", refusal.c_str());
            GetApp()->SetStatusMsg(g_statusFailed);
            continue;
          }

          std::error_code dirEc;
          std::filesystem::create_directories(target, dirEc);
        }

        const String dstLayer = GetResourceLayer(target);

        // Last line of defence: a typed resource only goes into a layer the engine resolves it
        // through, so it never ends up somewhere no path can reach it.
        String refusal;
        if (!CanMoveEntry(entry, dstLayer, &refusal))
        {
          TK_WRN("Move refused: %s", refusal.c_str());
          GetApp()->SetStatusMsg(g_statusFailed);
          continue;
        }

        const String src = entry.GetFullPath();
        String newPath   = ConcatPaths({target, entry.m_fileName + entry.m_ext});
        std::error_code errCode;
        std::filesystem::rename(src, newPath, errCode);
        if (errCode)
        {
          // Say which entry was going where and why it failed: a silent failure here is
          // indistinguishable from a drop that never happened.
          TK_ERR("Move failed: \"%s\" -> \"%s\": %s",
                 GetRelativeResourcePath(src).c_str(),
                 GetRelativeResourcePath(newPath).c_str(),
                 errCode.message().c_str());
          GetApp()->SetStatusMsg(g_statusFailed);
        }
        else
        {
          moved     = true;
          movedDir |= entry.m_isDirectory;
        }
      }

      // A drag can move the entry between two asset browsers, so both ends are refreshed: only
      // marking the views of this window left the browser the entry came from showing a file
      // that is no longer there. Moving a folder relocates a whole branch for every tree too.
      // Routing into a group can create the group's folder in a resource folder that had none.
      if (moved)
      {
        FolderWindow::RefreshAllAssetBrowsers(movedDir || toGroup);
      }

      g_dragBeginView = nullptr;
      g_carryingFiles = false;
      g_selectedFiles.clear();
    }

    void FolderView::MoveTo(const String& dst)
    {
      if (ImGui::BeginDragDropTarget())
      {
        String reason;
        bool acceptable = true;

        // Peek at the payload before accepting it: an incompatible destination has to stay
        // unaccepted, otherwise ImGui highlights it as a valid target and the drop moves an asset
        // to a folder the engine cannot resolve it from (a mesh under Prefabs is unreachable for
        // MeshPath, and the browser offers no way back).
        if (const ImGuiPayload* drag = ImGui::GetDragDropPayload())
        {
          if (drag->IsDataType("BrowserDragZone"))
          {
            acceptable = CanTakeDraggedEntries(dst, &reason);
          }
        }

        if (!acceptable)
        {
          // The destination stays unaccepted, so ImGui never marks it as a valid target: the item is
          // marked red instead, and the reason is reported once, when the button comes up.
          const ImVec2 min = ImGui::GetItemRectMin();
          const ImVec2 max = ImGui::GetItemRectMax();
          ImGui::GetForegroundDrawList()->AddRect(min, max, IM_COL32(226, 74, 74, 255), 6.0f, 0, 2.5f);

          if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
          {
            TK_ERR("Move refused: %s", reason.c_str());
            GetApp()->SetStatusMsg(g_statusFailed);
          }
        }
        else if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("BrowserDragZone"))
        {
          DropFiles(dst);
        }

        ImGui::EndDragDropTarget();
      }
    }

  } // namespace Editor
} // namespace ToolKit
