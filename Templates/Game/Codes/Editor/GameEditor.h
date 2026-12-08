/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file GameEditor.h Editor half of the game.
 *
 * Everything under Codes/Editor/ is compiled only into the plugin the editor loads (the PLUGIN_BUILD branch of
 * Codes/CMakeLists.txt), which also links the editor and defines TK_GAME_EDITOR. The standalone, web and Android
 * builds never see these files, so editor tooling written here costs the shipped game nothing.
 *
 * The editor is reached through EditorApi.h only: console commands, Modules menu entries, Add menu entries for
 * the game's own entity and component classes, and debug geometry.
 */

#include <ToolKit.h>

namespace ToolKit
{
  namespace GameEditor
  {

    /**
     * Owner of everything this game registers with the editor, and the name of its Modules submenu. It is the
     * project name, set by Codes/CMakeLists.txt.
     */
    extern const String Owner;

    /** Registers the game's editor tooling. Game::OnLoad calls it, on every load and hot reload. */
    void Register();

    /**
     * Takes every registration back out (EditorApi UnregisterOwner). Game::OnUnload calls it, before the editor
     * frees the library; an entry left behind would point into unloaded code.
     */
    void Unregister();

  } // namespace GameEditor
} // namespace ToolKit
