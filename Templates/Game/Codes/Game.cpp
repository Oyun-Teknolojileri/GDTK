/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Game.h"

#ifdef TK_GAME_EDITOR
  // Only in the plugin the editor loads; see Editor/GameEditor.h.
  #include "Editor/GameEditor.h"
#endif

ToolKit::Game Self;

extern "C" TK_PLUGIN_API ToolKit::Game* TK_STDCAL GetInstance() { return &Self; }

namespace ToolKit
{
  void Game::Init(Main* master) { Main::SetProxy(master); }

  void Game::Destroy() {}

  void Game::Frame(float deltaTime) {}

  void Game::OnLoad(XmlDocumentPtr state)
  {
#ifdef TK_GAME_EDITOR
    GameEditor::Register();
#endif
  }

  void Game::OnUnload(XmlDocumentPtr state)
  {
#ifdef TK_GAME_EDITOR
    GameEditor::Unregister();
#endif
  }

  void Game::OnPlay() {}

  void Game::OnPause() {}

  void Game::OnResume() {}

  void Game::OnStop() {}

} // namespace ToolKit
