/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "EditorTypes.h"

namespace ToolKit
{
  namespace Editor
  {

    class TK_EDITOR_API DirectoryEntry
    {
     public:
      DirectoryEntry();
      explicit DirectoryEntry(const String& fullPath);
      String GetFullPath() const;
      ResourceManager* GetManager() const;
      RenderTargetPtr GetThumbnail() const;
      /** Returns the name the browser shows for the entry: the display name if set, the file name otherwise. */
      const String& GetDisplayName() const;

     public:
      String m_ext;
      String m_fileName;
      String m_rootPath;
      /**
       * Name shown in place of the file name. An asset group lists its folders under the name of the
       * resource folder they are in (Meshes/city is shown as Meshes), the path still points at them.
       */
      String m_displayName;
      bool m_isDirectory = false;
      bool m_cutting     = false;

     private:
      MaterialPtr m_tempThumbnailMaterial = nullptr;
    };

  } // namespace Editor
} // namespace ToolKit