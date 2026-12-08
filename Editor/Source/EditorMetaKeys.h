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

    /**
     * @brief Adds a new menu entry to Editor for a registered class.
     * External classes with this meta key, causes to add new classes to the Editor's menu system.
     * The classes are added according to the specified menu descriptor pattern.
     *
     * This is the way in for code that does not link the editor, a game plugin above all: the key rides on the
     * class meta, the editor reads it when the class registers with the ObjectFactory and drops the entry when
     * the class unregisters (the plugin unloads). It lands in the same table as RegisterEntityMenuItem in
     * EditorApi.h, which is the way in for editor side code. Only classes that register after the editor is up
     * are seen, which is every plugin class.
     *
     * Menu descriptor pattern is a string that follows the pattern "Menu/SubMenu/Class:Name".
     * The "Menu/SubMenu" defines the location in the target menu where the class will appear.
     * The "Class" is the identifier used to construct the object, typically obtained from T::StaticClass()->Name.
     * The "Name" is the display name for the object in the menu.
     */
    constexpr StringView EntityMenuMetaKey    = "EntityMenuMetaKey";

    /** Same as EntityMenuMetaKey, for the component view's Add Component menu (RegisterComponentMenuItem). */
    constexpr StringView ComponentMenuMetaKey = "ComponentMenuMetaKey";

  } // namespace Editor
} // namespace ToolKit
