/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "DirectoryEntry.h"
#include "MaterialView.h"
#include "Window.h"

#include <deque>
#include <set>

namespace ToolKit
{
  namespace Editor
  {

    struct TK_EDITOR_API FileDragData
    {
      int NumFiles             = 0;
      DirectoryEntry** Entries = nullptr;
    };

    // FolderView
    //////////////////////////////////////////

    class FolderWindow;

    /** The class that is responsible for showing / managing contents of a folder. */
    class TK_EDITOR_API FolderView
    {
     public:
      FolderView();
      ~FolderView();
      FolderView(FolderWindow* parent);

      void Show();
      void SetDirty();
      void SetPath(const String& path);
      const String& GetPath() const;

      /**
       * Root part of the path is returned. Root is one level after Resource.
       * Ex: ".../Resource/Audio". For the resources folder itself there is no
       * level after Resources, so its own path is returned.
       */
      String GetRoot() const;

      void Iterate();
      int Exist(const String& file, const String& ext);

      /**
       * Shows the context menus of an entry. windowMenu adds the menu of the view background, which
       * creates content in the view's folder; a section of the unified view leaves it out, because
       * several sections share one background there.
       */
      void ShowContextMenu(DirectoryEntry* entry = nullptr, bool windowMenu = true);
      void Refresh();
      float GetThumbnailZoomPercent(float thumbnailZoom);

      /** Selects the given folder, creates a folder view for it if it has none yet. */
      static int SelectFolder(FolderWindow* window, const String& path);
      void DropFiles(const String& dst); //!< drop selectedFiles

      static const FileDragData& GetFileDragData();

      /**
       * Drops the process wide file operation state (selection, clipboard, drag payload).
       *
       * The state holds DirectoryEntry* into the m_entries of the FolderViews a FolderWindow owns,
       * so a FolderWindow must call this from its destructor, otherwise closing an asset browser
       * leaves dangling pointers behind for every other one to dereference.
       */
      static void ReleaseFileOperationState();

      /** Draws the search box, the thumbnail zoom and the save button. The search text goes to filter. */
      void DrawSearchBar(String& filter);

      /**
       * Draws the files of this folder as one section of the unified view: a collapsible header named
       * title, which also takes dropped files, followed by the items that pass the filter. Subfolders
       * are left out, the unified view lists them as asset groups of their own.
       * @return Whether an item of the section was clicked.
       */
      bool ShowGroupSection(const String& title, const String& filter);

      /** Returns the number of files ShowGroupSection would draw with the given filter. */
      int CountGroupSectionItems(const String& filter) const;

      /**
       * Handles the copy / cut / delete keys for the selection. allowPaste lets Ctrl+V paste into this
       * view's folder; the unified view turns it off, its sections do not own the shared background.
       */
      void HandleCopyPasteDelete(bool allowPaste = true);

      /**
       * Drops the drag state once ImGui has ended the drag, and clears the selection on a click on the
       * background of the current window. This is the part of the background handling that does not
       * depend on a destination folder.
       * @return Whether a browser drag is still in progress.
       */
      static bool ReleaseFinishedDrag();

     private:
      /**
       * Draws the items of the view. groupSection leaves the subfolders and the background context menu
       * out, which is how the unified view shows a folder.
       * @return Whether an item was clicked.
       */
      bool DrawItems(const String& filter, bool groupSection);

      /**
       * Handles a drop on the background of the view, plus the feedback for a payload the view
       * cannot take. anyButtonClicked tells whether an item of this view was clicked this frame.
       */
      void HandleDropOnBackground(bool anyButtonClicked);

      /**
       * Removes an entry: a directory goes away with its content, a file is dropped from the
       * resource manager that owns it first. Failures are reported, not thrown, so a folder
       * that cannot be removed leaves the editor running.
       */
      void DeleteEntry(DirectoryEntry* entry);

      static void PasteFiles(const String& path);
      void CreateItemActions();
      void MoveTo(const String& dst); // Imgui Drop target.

      void DetermineAndSetBackgroundColor(bool isSelected, int index);
      bool IsMultiSelecting();

      /** Selects the files between two entry index(including a and b) */
      void SelectFilesInRange(int a, int b);

     public:
      int m_folderIndex      = -1;

      // Indicates this is a root folder (one level under Resources) and currently selected in the FolderWindow.
      bool m_currRoot        = false;
      // Indicates this is a root folder (one level under Resources or the resources folder itself)
      bool m_root            = false;
      // States if the tab is visible. Doesn't necessarily mean active, its just a tab in the FolderView.
      bool m_visible         = false;
      /**
       * States that the tab was clicked on the previous frame. ImGui queues the focus of a clicked
       * tab and applies it on the next one, so the click has to be remembered for the frame the tab
       * comes up selected to tell it apart from ImGui picking a tab on its own.
       */
      bool m_clicked         = false;
      // Active tab, whose content is being displayed.
      bool m_active          = false;

      bool m_onlyNativeTypes = true;

      std::vector<DirectoryEntry> m_entries;
      Vec2 m_iconSize           = Vec2(50.0f);

      int m_lastClickedEntryIdx = -1;
      String m_folder;
      String m_path;

     private:
      FolderWindow* m_parent = nullptr;
      bool m_dirty           = false;
      IVec2 m_contextBtnSize = IVec2(75, 20);
      String m_filter        = "";
      std::unordered_map<String, std::function<void(DirectoryEntry*, FolderView*)>> m_itemActions;

      // If you change this value, change the calculation of thumbnail zoom
      float m_thumbnailMaxZoom = 300.f;
    };

    // FolderWindow
    //////////////////////////////////////////

    /** Window that is responsible of showing folder views and a structure of all folders in provided path. */
    class TK_EDITOR_API FolderWindow : public Window
    {
     public:
      TKDeclareClass(FolderWindow, Window);

      FolderWindow();
      virtual ~FolderWindow();
      void Show() override;

      /** Reiterate all the views and updates their content. */
      void UpdateContent();
      /** Returns the view in the given index of the entry list. */
      FolderView& GetView(int indx);
      /** Returns active folder view. */
      FolderView* GetActiveView();
      /** Sets the active view. */
      void SetActiveView(int index);
      /** Sets the active view. */
      void SetActiveView(FolderView* view);
      /** Checks if the given path exist in folder views. */
      int Exist(const String& path);
      /**
       * Returns the folder paths from the tree root (the resources or the engine
       * folder) down to the given folder, the root first.
       */
      StringArray GetFolderChain(const String& path) const;
      /** Returns the DirectoryEntry for the given path. */
      bool GetFileEntry(const String& fullPath, DirectoryEntry& entry);
      /** Adds a folder view to entries. */
      void AddEntry(FolderView& view);
      /** Invalidates all views which causes them to be re filled with file content. */
      void SetViewsDirty();

      /**
       * Marks the views of every asset browser dirty so they read their folder again, and their
       * folder hierarchies as well when the change touched the hierarchy.
       *
       * A file operation is never local to the window that ran it: a drag can move an entry
       * between two asset browsers, a paste can drop it into one that another cut it from, and a
       * folder that appears or disappears belongs to the hierarchy every browser's tree draws.
       * Refreshing only the window that ran the operation leaves the other one showing files that
       * are not there anymore.
       */
      static void RefreshAllAssetBrowsers(bool includeTrees = false);
      /**
       * Marks the folder hierarchy dirty. The tree is rebuilt from the file system
       * right before it is drawn next time, which makes it safe to call while the
       * tree or a folder view is still being iterated over.
       */
      void SetTreeDirty();
      /** Reconstructs hierarchic folder tree. */
      void ReconstructFolderTree();
      /** Iterates the folders in the resource path. */
      void IterateFolders(bool includeEngine);

      /**
       * Returns the view of the given folder, creating it and the views of the folders leading to it
       * when they do not exist yet. The active view is left alone.
       */
      FolderView* GetOrCreateView(const String& path);

      /**
       * Switches between the folder view and the unified view. The folder view shows the resource
       * folders as they are on disk (Meshes/city, Textures/city, ...). The unified view groups the
       * same subfolder of every resource folder into one asset group (city: meshes, textures, ...),
       * so an import can be looked at and removed in one place.
       */
      void SetUnifiedView(bool unified);
      bool IsUnifiedView() const;

     protected:
      XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
      XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

     private:
      /**
       * Returns the views from the tree root down to the active folder, so every
       * depth of the open path keeps its tab and the parent tabs stay reachable.
       */
      IntArray GetAscendants();
      /** Returns active folder's sibling views. */
      IntArray GetSiblings();
      /** Based on selected folder, updates the current root folder. */
      void UpdateCurrentRoot();

      void ShowFolderTree();
      /** Adds the folder hierarchy under the given path to the tree, returns the index of its root node. */
      int CreateTreeRec(const String& path);
      void DrawTreeRec(int index, float depth);
      void Iterate(const String& path, bool clear, bool addEngine = true);

      /** Draws the button that switches between the folder view and the unified view. */
      void ShowViewModeToggle();

      // Unified view
      //////////////////////////////////////////

      /** Rebuilds the asset groups from the project resource folders. */
      void ReconstructGroupTree();
      void ShowGroupTree();
      void DrawGroupTreeRec(int index);
      /** Draws the content of the active asset group, one section per resource folder. */
      void ShowGroupContent();
      /** Returns the index of the asset group with the given relative path, -1 if there is none. */
      int FindGroup(const String& relPath) const;
      /** Asks for confirmation, then removes every folder of the asset group and the resources in them. */
      void RequestDeleteGroup(int index);

     private:
      /** A folder that belongs to an asset group: the resource folder it is under and its path. */
      struct GroupFolder
      {
        String layer;
        String path;
      };

      /**
       * The same subfolder of every resource folder. The group with the empty relative path is the
       * resource folders themselves, the files that are in no subfolder.
       */
      struct AssetGroup
      {
        String relPath;
        String name;
        std::vector<GroupFolder> folders;
        IntArray childs;
      };

     private:
      struct FolderNode
      {
        FolderNode() {}

        FolderNode(int idx, String p, String n) : index(idx), path(std::move(p)), name(std::move(n)) {}

        String path = "undefined";
        String name = "undefined";
        IntArray childs;
        int index = -1;
      };

      /**
       * Flat resource content. A deque, because a folder view can create the
       * views of its parents while it is being drawn, and an entry list that
       * moved its elements would invalidate the reference in use.
       */
      std::deque<FolderView> m_entries;
      /** Hierarchic resource content. */
      std::vector<FolderNode> m_folderNodes;
      /**  Active folder whose contents get shown. */
      int m_activeFolder       = 0;
      /** Hierarchy tree maximum width. */
      float m_maxTreeNodeWidth = 160.0f;
      /**  Whether show the tree structure of the resource. */
      bool m_showStructure     = true;
      /** Root nodes of m_folderNodes in display order, the project resources next to the engine ones. */
      IntArray m_treeRoots;
      /** States if the hierarchy needs to be rebuilt before it is drawn next time. */
      bool m_treeDirty = false;
      /**
       * Folders the tree is drawn with open. A tree node is ImGui state that no layout file holds,
       * so the window persists it and hands it back on the first draw after a load.
       */
      std::set<String> m_openFolders;
      /** Open folders whose stored state has already been handed to ImGui. */
      std::set<String> m_restoredFolders;

      /** States if the unified view is shown instead of the folder view. */
      bool m_unifiedView = false;
      /** Asset groups, the first one is the root group. */
      std::vector<AssetGroup> m_groups;
      /** States if the asset groups need to be rebuilt before they are drawn next time. */
      bool m_groupsDirty = true;
      /** Relative path of the asset group whose content is shown. Empty for the root group. */
      String m_activeGroup;
      /** Search text of the unified view. */
      String m_groupFilter;
    };

  } // namespace Editor
} // namespace ToolKit
