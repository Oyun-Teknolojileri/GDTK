/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "EditorApi.h"

#include "App.h"
#include "ConsoleWindow.h"
#include "DynamicMenu.h"

#include <map>
#include <mutex>

namespace ToolKit
{
  namespace Editor
  {

    namespace
    {

      /**
       * The command table lives here rather than inside ConsoleWindow because a
       * module comes up before any window exists and has no way to reach one.
       * The console reads this table for its command list, its auto complete and
       * its execution, so both registration paths end up in one place.
       *
       * Process lifetime state, but it holds no engine object: the entries are
       * `std::function`s over numbers and strings (see EditorApi.h), and the
       * editor's own executors are plain function pointers.
       */
      std::mutex& CommandMutex()
      {
        static std::mutex mutex;
        return mutex;
      }

      std::map<String, ConsoleCommandFn>& CommandTable()
      {
        static std::map<String, ConsoleCommandFn> commands;
        return commands;
      }

      /**
       * The Modules menu is drawn from this table by UI::ShowMenuModules. It is
       * a flat list in registration order rather than a tree: grouping by module
       * happens at draw time, so a module can register from wherever it comes up
       * without the editor having to know the module set in advance.
       *
       * Same lifetime rule as the command table: the entries are `std::function`s
       * over numbers and strings, never engine objects.
       */
      std::mutex& ModuleMenuMutex()
      {
        static std::mutex mutex;
        return mutex;
      }

      ModuleMenuItemArray& ModuleMenuTable()
      {
        static ModuleMenuItemArray items;
        return items;
      }

      /**
       * Debug draw callbacks, by name. Same lifetime rule as the tables above: the callbacks capture no
       * engine object, the scene and the selection are handed to them per call.
       */
      std::mutex& DebugDrawMutex()
      {
        static std::mutex mutex;
        return mutex;
      }

      std::map<String, DebugDrawFn>& DebugDrawTable()
      {
        static std::map<String, DebugDrawFn> callbacks;
        return callbacks;
      }

      /**
       * One Add menu: the registered classes and the menus built from them. The menus are rebuilt only when an
       * entry changes, not per draw. Holds strings and plain menu structs, no engine object.
       */
      struct ClassMenuTable
      {
        struct Entry
        {
          String menuPath;
          String className;
          String label;
        };

        std::vector<Entry> entries;
        DynamicMenuPtrArray menus;
        bool dirty = false;
      };

      std::mutex& ClassMenuMutex()
      {
        static std::mutex mutex;
        return mutex;
      }

      ClassMenuTable& EntityMenuTable()
      {
        static ClassMenuTable table;
        return table;
      }

      ClassMenuTable& ComponentMenuTable()
      {
        static ClassMenuTable table;
        return table;
      }

      bool RegisterClassMenuItem(ClassMenuTable& table,
                                 const String& menuPath,
                                 const String& className,
                                 const String& label)
      {
        // The menu builder splits on '/' and on the last ':', so neither may appear in the class or the label.
        const auto hasSeparator = [](const String& text) -> bool
        { return text.find_first_of("/:") != String::npos; };

        if (menuPath.empty() || className.empty() || label.empty() || hasSeparator(className) ||
            hasSeparator(label) || menuPath.find(':') != String::npos)
        {
          TK_WRN("Malformed menu entry: '%s/%s:%s'.", menuPath.c_str(), className.c_str(), label.c_str());
          return false;
        }

        std::lock_guard<std::mutex> lock(ClassMenuMutex());

        for (const ClassMenuTable::Entry& entry : table.entries)
        {
          if (entry.className == className)
          {
            return false;
          }
        }

        table.entries.push_back({menuPath, className, label});
        table.dirty = true;
        return true;
      }

      bool UnregisterClassMenuItem(ClassMenuTable& table, const String& className)
      {
        std::lock_guard<std::mutex> lock(ClassMenuMutex());

        for (auto it = table.entries.begin(); it != table.entries.end(); ++it)
        {
          if (it->className == className)
          {
            table.entries.erase(it);
            table.dirty = true;
            return true;
          }
        }

        return false;
      }

      DynamicMenuPtrArray GetClassMenus(ClassMenuTable& table)
      {
        std::lock_guard<std::mutex> lock(ClassMenuMutex());

        if (table.dirty)
        {
          StringArray descriptors;
          descriptors.reserve(table.entries.size());
          for (const ClassMenuTable::Entry& entry : table.entries)
          {
            descriptors.push_back(entry.menuPath + "/" + entry.className + ":" + entry.label);
          }

          table.menus.clear();
          ConstructDynamicMenu(descriptors, table.menus);
          table.dirty = false;
        }

        return table.menus;
      }

    } // namespace

    bool RegisterConsoleCommand(const String& name, const ConsoleCommandFn& fn)
    {
      if (name.empty() || fn == nullptr)
      {
        return false;
      }

      std::lock_guard<std::mutex> lock(CommandMutex());

      if (CommandTable().find(name) != CommandTable().end())
      {
        TK_WRN("Console command '%s' is already registered.", name.c_str());
        return false;
      }

      CommandTable()[name] = fn;
      return true;
    }

    bool UnregisterConsoleCommand(const String& name)
    {
      std::lock_guard<std::mutex> lock(CommandMutex());
      return CommandTable().erase(name) > 0;
    }

    ConsoleCommandFn FindConsoleCommand(const String& name)
    {
      std::lock_guard<std::mutex> lock(CommandMutex());

      const auto command = CommandTable().find(name);
      if (command == CommandTable().end())
      {
        return nullptr;
      }

      return command->second;
    }

    StringArray GetConsoleCommandNames()
    {
      std::lock_guard<std::mutex> lock(CommandMutex());

      StringArray names;
      names.reserve(CommandTable().size());
      for (const auto& command : CommandTable())
      {
        names.push_back(command.first);
      }

      return names;
    }

    void WriteConsoleLine(const String& message, LogType type)
    {
      // Called before the editor has an App (module startup) and after it is
      // gone (shutdown); the line is simply dropped in both cases.
      Editor::App* app = GetApp();
      if (app == nullptr)
      {
        return;
      }

      if (ConsoleWindowPtr console = app->GetConsole())
      {
        console->AddLog(message, type);
      }
    }

    bool RegisterModuleMenuItem(const String& moduleName,
                                const String& label,
                                const MenuActionFn& action,
                                const MenuEnabledFn& enabled,
                                const String& shortcut)
    {
      if (moduleName.empty() || label.empty() || action == nullptr)
      {
        return false;
      }

      std::lock_guard<std::mutex> lock(ModuleMenuMutex());

      for (const ModuleMenuItem& item : ModuleMenuTable())
      {
        if (item.m_module == moduleName && item.m_label == label)
        {
          TK_WRN("Module '%s' already registered the menu entry '%s'.", moduleName.c_str(), label.c_str());
          return false;
        }
      }

      ModuleMenuItem item;
      item.m_module   = moduleName;
      item.m_label    = label;
      item.m_action   = action;
      item.m_enabled  = enabled;
      item.m_shortcut = shortcut;

      ModuleMenuTable().push_back(item);
      return true;
    }

    void UnregisterModuleMenu(const String& moduleName)
    {
      std::lock_guard<std::mutex> lock(ModuleMenuMutex());

      ModuleMenuItemArray& items = ModuleMenuTable();
      for (ModuleMenuItemArray::iterator it = items.begin(); it != items.end();)
      {
        if (it->m_module == moduleName)
        {
          it = items.erase(it);
        }
        else
        {
          ++it;
        }
      }
    }

    ModuleMenuItemArray GetModuleMenuItems()
    {
      std::lock_guard<std::mutex> lock(ModuleMenuMutex());
      return ModuleMenuTable();
    }

    bool RegisterEntityMenuItem(const String& menuPath, const String& className, const String& label)
    {
      return RegisterClassMenuItem(EntityMenuTable(), menuPath, className, label);
    }

    bool RegisterComponentMenuItem(const String& menuPath, const String& className, const String& label)
    {
      return RegisterClassMenuItem(ComponentMenuTable(), menuPath, className, label);
    }

    bool UnregisterEntityMenuItem(const String& className)
    {
      return UnregisterClassMenuItem(EntityMenuTable(), className);
    }

    bool UnregisterComponentMenuItem(const String& className)
    {
      return UnregisterClassMenuItem(ComponentMenuTable(), className);
    }

    DynamicMenuPtrArray GetEntityMenus() { return GetClassMenus(EntityMenuTable()); }

    DynamicMenuPtrArray GetComponentMenus() { return GetClassMenus(ComponentMenuTable()); }

    bool RegisterDebugDrawFn(const String& name, const DebugDrawFn& fn)
    {
      if (name.empty() || fn == nullptr)
      {
        return false;
      }

      std::lock_guard<std::mutex> lock(DebugDrawMutex());

      if (DebugDrawTable().find(name) != DebugDrawTable().end())
      {
        TK_WRN("Debug draw callback '%s' is already registered.", name.c_str());
        return false;
      }

      DebugDrawTable()[name] = fn;
      return true;
    }

    bool UnregisterDebugDrawFn(const String& name)
    {
      std::lock_guard<std::mutex> lock(DebugDrawMutex());
      return DebugDrawTable().erase(name) > 0;
    }

    void RunDebugDrawFns(Scene* scene, const EntityPtrArray& selected, EntityPtrArray& debugObjects)
    {
      if (scene == nullptr)
      {
        return;
      }

      // Called outside the lock, on a copy: a callback may register or unregister one itself.
      std::map<String, DebugDrawFn> callbacks;
      {
        std::lock_guard<std::mutex> lock(DebugDrawMutex());
        callbacks = DebugDrawTable();
      }

      for (const auto& callback : callbacks)
      {
        callback.second(scene, selected, debugObjects);
      }
    }

  } // namespace Editor
} // namespace ToolKit
