/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "GameEditor.h"

#include <EditorApi.h>

namespace ToolKit
{
  namespace GameEditor
  {

    const String Owner = TK_GAME_NAME;

    void Register()
    {
      // Register with Owner as the last argument, so Unregister takes it out again. Examples:
      //
      //   Editor::RegisterComponentMenuItem("Game", MyComponent::StaticClass()->Name, "My Component", Owner);
      //   Editor::RegisterEntityMenuItem("Game", MyEntity::StaticClass()->Name, "My Entity", Owner);
      //   Editor::RegisterConsoleCommand("MyCommand", MyCommandExec, Owner);
      //   Editor::RegisterDebugDrawFn(Owner, MyDebugDraw, Owner);
      //   Editor::RegisterModuleMenuItem(Owner, "Do Something", MyAction); // Modules -> <Owner>
      //
      // Callbacks run in the editor's frame and must not capture engine objects: they live in editor tables
      // that outlive the scene (see EditorApi.h).
    }

    void Unregister() { Editor::UnregisterOwner(Owner); }

  } // namespace GameEditor
} // namespace ToolKit
