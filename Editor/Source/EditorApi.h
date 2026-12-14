/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file EditorApi.h The surface the editor exports to its modules.
 *
 * A module links against the editor and calls these functions to plug itself
 * into the running editor: console commands, console output, the Modules menu,
 * the Add menus and debug geometry. The callers are the editor halves of engine
 * modules (compiled into Editor.exe), editor plugins, and the editor half of a
 * game (Codes/Editor/ of a game project, compiled only into the plugin the editor
 * loads - never into the standalone game).
 *
 * Owners: every registration can name an owner, and UnregisterOwner(owner) takes
 * all of that owner's entries out in one call. Code that can be unloaded - a game
 * or an editor plugin - registers under its own name and calls UnregisterOwner
 * from its unload, so no table is left holding a function from a freed library.
 * Code compiled into Editor.exe is never unloaded and may leave the owner empty.
 *
 * The editor side of the contract is ConsoleWindow: it drains the same registry
 * for its command list, its auto complete and its command execution, so a
 * command a module registers behaves exactly like a built in one.
 *
 * Rules for the executors:
 *   - they are called on the main thread, from the console or the frame loop;
 *   - they must not capture engine objects. The registry outlives the windows
 *     and the scene, so a captured Entity/Mesh/Viewport would keep it alive past
 *     the engine teardown (see "Object Lifetime & Shutdown Order" in AGENTS.md).
 *     A plain function or a lambda over numbers and strings is what belongs
 *     here.
 */

#include "EditorTypes.h"

#include <Logger.h>

namespace ToolKit
{
  namespace Editor
  {

    // Command line word processing. "<Command> arg --tag value" is parsed into
    // a named command and a list of tag/value pairs; a single argument without
    // a tag lands under an empty tag name.
    typedef std::pair<String, StringArray> TagArg;
    typedef std::vector<TagArg> TagArgArray;
    typedef std::function<void(TagArgArray)> ConsoleCommandFn;

    /**
     * Adds a command to the console, the command palette and the auto complete.
     * @param name Command as the user types it, case sensitive.
     * @param fn The executor. See the rules above for what it may capture.
     * @return False when the name is already taken; the first registration wins,
     * so a module cannot shadow a built in command.
     */
    TK_EDITOR_API bool RegisterConsoleCommand(const String& name,
                                              const ConsoleCommandFn& fn,
                                              const String& owner = "");

    /**
     * Removes a command. Modules call this from their shutdown so the console
     * never holds a pointer into code that is going away.
     * @return False when no command with that name is registered.
     */
    TK_EDITOR_API bool UnregisterConsoleCommand(const String& name);

    /** Returns the executor for a command, or an empty function when there is none. */
    TK_EDITOR_API ConsoleCommandFn FindConsoleCommand(const String& name);

    /** Names of every registered command, sorted. */
    TK_EDITOR_API StringArray GetConsoleCommandNames();

    /**
     * Writes a line into the editor console. Works before the console window
     * exists and after it is gone - the line is dropped in the second case - so
     * a module can report its own startup.
     * @param message The text to show.
     * @param type Severity, which picks the colour and the filter bucket.
     */
    TK_EDITOR_API void WriteConsoleLine(const String& message, LogType type = LogType::Memo);

    // Modules menu
    //////////////////////////////////////////

    /** Runs when a module menu entry is picked. Called on the main thread. */
    typedef std::function<void()> MenuActionFn;

    /** Answers whether a module menu entry is enabled right now. Called per frame. */
    typedef std::function<bool()> MenuEnabledFn;

    /** Answers whether a checkbox entry is ticked right now. Called per frame. */
    typedef std::function<bool()> MenuCheckedFn;

    /** What a Modules menu entry draws as. */
    enum class ModuleMenuItemKind
    {
      Action,   //!< A plain entry; picking it runs the action.
      Checkbox  //!< An entry with a check mark; picking it runs the action, which toggles the state.
    };

    /** One entry of the Modules menu, as the editor draws it. */
    struct ModuleMenuItem
    {
      String m_module;                                        //!< Submenu it belongs to, the module name.
      String m_label;                                         //!< Text of the entry.
      String m_shortcut;                                      //!< Display only; the editor binds no key for it.
      ModuleMenuItemKind m_kind = ModuleMenuItemKind::Action; //!< How the entry is drawn.
      MenuActionFn m_action;                                  //!< What picking it runs.
      MenuEnabledFn m_enabled;                                //!< Optional; empty means always enabled.
      MenuCheckedFn m_checked;                                //!< Checkbox only, whether it is ticked.
    };

    typedef std::vector<ModuleMenuItem> ModuleMenuItemArray;

    /**
     * Adds an entry under Modules -> <moduleName>, so a module gets a menu
     * without the editor carrying a line of its UI code. The editor draws the
     * top level Modules menu only when at least one entry is registered; a
     * module that registers nothing contributes no submenu.
     *
     * `action` and `enabled` follow the same rule as a console command: they run
     * on the main thread and must not capture engine objects, because the table
     * outlives the windows and the scene (see "Object Lifetime & Shutdown Order"
     * in AGENTS.md).
     *
     * @param moduleName Submenu label, e.g. the module name.
     * @param label Text of the entry.
     * @param action What picking the entry runs.
     * @param enabled Optional predicate for greying the entry out.
     * @param shortcut Optional text shown on the right; not a key binding.
     * @return False when the module already registered an entry with that label.
     */
    TK_EDITOR_API bool RegisterModuleMenuItem(const String& moduleName,
                                              const String& label,
                                              const MenuActionFn& action,
                                              const MenuEnabledFn& enabled = nullptr,
                                              const String& shortcut       = "");

    /**
     * Adds a checkbox under Modules -> <moduleName>. Picking it runs `toggle`; the check mark shows what `checked`
     * answers, so the state stays on the module's side. Same rules as RegisterModuleMenuItem.
     */
    TK_EDITOR_API bool RegisterModuleMenuCheckbox(const String& moduleName,
                                                  const String& label,
                                                  const MenuCheckedFn& checked,
                                                  const MenuActionFn& toggle,
                                                  const MenuEnabledFn& enabled = nullptr);

    /** Removes every entry of a module. Called from the module's shutdown. */
    TK_EDITOR_API void UnregisterModuleMenu(const String& moduleName);

    /** The registered entries, in registration order. The editor draws from this. */
    TK_EDITOR_API ModuleMenuItemArray GetModuleMenuItems();

    // Add menus
    //////////////////////////////////////////

    /**
     * Adds a class to the Add menu of the scene (entities) or of the component view (components), so a module
     * or a plugin puts its classes in front of the user without the editor naming them. Picking the entry
     * creates the class through the ObjectFactory, so the class has to be registered there by then.
     *
     * @param menuPath Submenu the entry goes into, "Menu" or "Menu/SubMenu". Not empty.
     * @param className The ObjectFactory class name, usually T::StaticClass()->Name.
     * @param label Text of the entry. Neither it nor the class name may contain '/' or ':'.
     * @param owner Optional owner, for UnregisterOwner.
     * @return False for a malformed entry or when the class is already in that menu.
     */
    TK_EDITOR_API bool RegisterEntityMenuItem(const String& menuPath,
                                              const String& className,
                                              const String& label,
                                              const String& owner = "");

    /** Same as RegisterEntityMenuItem, for the component view's Add Component menu. */
    TK_EDITOR_API bool RegisterComponentMenuItem(const String& menuPath,
                                                 const String& className,
                                                 const String& label,
                                                 const String& owner = "");

    /**
     * Removes a class from the menu. A plugin does this when it unloads, before its classes leave the
     * ObjectFactory (UnregisterOwner covers it). @return False when the class is not in that menu.
     */
    TK_EDITOR_API bool UnregisterEntityMenuItem(const String& className);

    /** Same as UnregisterEntityMenuItem, for the Add Component menu. */
    TK_EDITOR_API bool UnregisterComponentMenuItem(const String& className);

    /** The registered entity classes as menus, the way the editor draws them. */
    TK_EDITOR_API DynamicMenuPtrArray GetEntityMenus();

    /** The registered component classes as menus, the way the editor draws them. */
    TK_EDITOR_API DynamicMenuPtrArray GetComponentMenus();

    // Debug drawing
    //////////////////////////////////////////

    /**
     * Adds per frame debug geometry to the scene viewports.
     * @param scene The scene being drawn.
     * @param selected The selected entities of that scene.
     * @param debugObjects Output. Append the entities to draw this frame, usually LineBatch objects; the
     *                     editor draws them once and drops them, so build them per call and keep no reference.
     */
    typedef std::function<void(Scene* scene, const EntityPtrArray& selected, EntityPtrArray& debugObjects)>
        DebugDrawFn;

    /**
     * Adds a debug draw callback, so a module can visualize its own data (a collision shape, a volume) without
     * the editor renderer knowing the module. Called on the render path once per scene viewport and frame.
     *
     * Same lifetime rule as a console command: the callback must not capture engine objects; it gets the
     * scene and the selection as arguments instead.
     *
     * @param name Unique name of the callback, e.g. the module name.
     * @param fn The callback.
     * @param owner Optional owner, for UnregisterOwner.
     * @return False when the name is already taken.
     */
    TK_EDITOR_API bool RegisterDebugDrawFn(const String& name, const DebugDrawFn& fn, const String& owner = "");

    /** Removes a debug draw callback. @return False when no callback with that name is registered. */
    TK_EDITOR_API bool UnregisterDebugDrawFn(const String& name);

    /** Runs every registered debug draw callback. The editor renderer calls this. */
    TK_EDITOR_API void RunDebugDrawFns(Scene* scene, const EntityPtrArray& selected, EntityPtrArray& debugObjects);

    // Owners
    //////////////////////////////////////////

    /**
     * Removes everything registered under `owner`: console commands, Add menu entries, debug draw callbacks,
     * and the Modules menu entries whose module name is `owner`. A game or editor plugin calls this from its
     * unload; after it returns the editor holds no function from the plugin's library.
     * @param owner The owner the entries were registered with. An empty owner is ignored, so the editor's own
     *              unowned entries cannot be removed by accident.
     */
    TK_EDITOR_API void UnregisterOwner(const String& owner);

  } // namespace Editor
} // namespace ToolKit
