/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "PublishManager.h"

#include "App.h"

#include <Common/PlatformHelper.h>
#include <FileManager.h>
#include <PluginManager.h>

namespace ToolKit
{
  namespace Editor
  {

    void PublishManager::Publish(PublishPlatform platform, PublishConfig publishConfig, bool isAsync)
    {
      if (m_isBuilding)
      {
        TK_WRN("Toolkit is already building a project.");
        return;
      }

      String publishArguments = ConstructPublishArgs(platform, publishConfig, false);

      GetFileManager()->WriteAllText("PublishArguments.txt", publishArguments);
      GetApp()->SetStatusMsg(g_statusPublishing + g_statusNoTerminate);

      String packerPath = PlatformHelpers::GetPackerExecutablePath();

      // Close zip file before running packer, because packer will use this file as well,
      // this will cause errors otherwise.
      GetFileManager()->CloseZipFile();

      m_isBuilding                       = true;

      SysCommandDoneCallback afterPackFn = [&](int res) -> void
      {
        if (res != 0)
        {
          TK_ERR("Publish Failed.");
          GetApp()->SetStatusMsg(g_statusFailed);
        }
        else
        {
          TK_LOG("Publish Ended.");
          GetApp()->SetStatusMsg(g_statusSucceeded);
        }
        m_isBuilding = false;
      };

      if (platform == PublishPlatform::Web)
      {
        TK_LOG("Publishing to Web...");
      }
      else if (platform == PublishPlatform::Android)
      {
        TK_LOG("Publishing to Android...");
      }
      else if (platform == PublishPlatform::Windows)
      {
        TK_LOG("Publishing to Windows...");
      }
      else if (platform == PublishPlatform::Linux)
      {
        TK_LOG("Publishing to Linux...");
      }
      else
      {
        TK_LOG("Building Plugin...");

        afterPackFn = [=](int res) -> void
        {
          if (res != 0)
          {
            TK_ERR("Plugin Building Failed.");
            GetApp()->SetStatusMsg(g_statusFailed);
            m_isBuilding = false;
            return;
          }
          else
          {
            TK_LOG("Plugin Building Ended.");
            GetApp()->SetStatusMsg(g_statusSucceeded);
          }

          auto afterCompile = [=]() -> void
          {
            String fullPath = GetApp()->m_workspace->GetBinPath();
            if (platform == PublishPlatform::EditorPlugin)
            {
              fullPath = ConcatPaths({m_appName, "Bin", m_pluginName});
            }

            String binFile = fullPath + GetPluginExtention();
            if (PluginManager* plugMan = GetPluginManager())
            {
              if (fullPath.find("Plugins") != String::npos) // Deal with plugins
              {
                if (PluginRegister* reg = plugMan->Load(fullPath))
                {
                  reg->m_plugin->m_currentState = PluginState::Running;
                }
              }
              else // or game.
              {
                GetApp()->LoadGamePlugin();
              }
            }
          };

          // Reload at the end of frame.
          TKAsyncTask(WorkerManager::MainThread, afterCompile);

          m_isBuilding = false;
        };
      }

      GetApp()->ExecSysCommand(PackerCommand(packerPath, PublishConfig::Debug, true), isAsync, true, afterPackFn);
    }

    StringArray PublishManager::PackerCommand(const String& packerPath,
                                              PublishConfig publishConfig,
                                              bool packOnly) const
    {
      StringArray argv = {packerPath};

      // Pack only mode is the Pack Resources action: it exists to pack, so it always asks for it.
      const App* app = GetApp();
      const bool pack = packOnly || (publishConfig == PublishConfig::Debug ? app->m_packOnDebug
                                       : publishConfig == PublishConfig::Develop ? app->m_packOnDevelop
                                                                                 : app->m_packOnDeploy);

      if (pack)
      {
        argv.push_back("--pack");
      }

      if (!app->m_compressTextures)
      {
        argv.push_back("--no-compress");
      }

      return argv;
    }

    void PublishManager::Pack()
    {
      if (m_isBuilding)
      {
        TK_WRN("Toolkit is already building a project.");
        return;
      }

      // Platform and config is not important, this function will just pack the resources.
      String publishArguments = ConstructPublishArgs(PublishPlatform::Windows, PublishConfig::Debug, true);

      GetFileManager()->WriteAllText("PublishArguments.txt", publishArguments);
      GetApp()->SetStatusMsg(g_statusPacking + g_statusNoTerminate);

      String packerPath = PlatformHelpers::GetPackerExecutablePath();

      // Close zip file before running packer, because packer will use this file as well,
      // this will cause errors otherwise.
      GetFileManager()->CloseZipFile();

      m_isBuilding           = true;
      packerPath             = PathToString(std::filesystem::absolute(ConcatPaths({"..", packerPath})));

      const auto afterPackFn = [&](int res) -> void
      {
        if (res != 0)
        {
          TK_ERR("Packing Failed.");
          GetApp()->SetStatusMsg(g_statusFailed);
        }
        else
        {
          TK_LOG("Packing Ended.");
          GetApp()->SetStatusMsg(g_statusSucceeded);
        }
        m_isBuilding = false;
      };

      GetApp()->ExecSysCommand(PackerCommand(packerPath, PublishConfig::Debug, true), true, true, afterPackFn);
    }

    void PublishManager::SerializeSettings(XmlDocument* doc, XmlNode* settings) const
    {
      XmlNode* node = CreateXmlNode(doc, "Android", settings);
      WriteAttr(node, doc, "name", m_android.appName);
      WriteAttr(node, doc, "icon", m_android.icon);
      WriteAttr(node, doc, "minSdk", std::to_string(m_android.minSdk));
      WriteAttr(node, doc, "maxSdk", std::to_string(m_android.maxSdk));
      WriteAttr(node, doc, "orientation", std::to_string((int) m_android.oriantation));
      WriteAttr(node, doc, "abi", std::to_string((int) m_android.abi));
      WriteAttr(node, doc, "deploy", std::to_string((int) m_android.deployAfterBuild));
    }

    void PublishManager::DeSerializeSettings(XmlNode* settings)
    {
      // Start from the defaults, so nothing of the project that was open before stays.
      m_android     = AndroidPublishSettings();

      XmlNode* node = settings != nullptr ? settings->first_node("Android") : nullptr;
      if (node == nullptr)
      {
        return;
      }

      int oriantation = (int) m_android.oriantation;
      int abi         = (int) m_android.abi;

      ReadAttr(node, "name", m_android.appName);
      ReadAttr(node, "icon", m_android.icon);
      ReadAttr(node, "minSdk", m_android.minSdk);
      ReadAttr(node, "maxSdk", m_android.maxSdk);
      ReadAttr(node, "orientation", oriantation);
      ReadAttr(node, "abi", abi);
      ReadAttr(node, "deploy", m_android.deployAfterBuild);

      m_android.oriantation = (MobileOriantation) glm::clamp(oriantation, 0, (int) MobileOriantation::Portrait);
      m_android.abi         = (AndroidABI) glm::clamp(abi, 0, (int) AndroidABI::X86_64);
    }

    String PublishManager::MakeIconPath(const String& file)
    {
      const Workspace& workspace = *GetApp()->m_workspace;
      const Path project         = Path(workspace.GetActiveWorkspace()) / workspace.GetActiveProject().name;
      const Path full            = std::filesystem::absolute(file).lexically_normal();
      const Path relative        = full.lexically_relative(project.lexically_normal());

      const bool inProject       = !relative.empty() && *relative.begin() != "..";
      String icon                = PathToString(inProject ? relative : full);
      UnixifyPath(icon);

      return icon;
    }

    String PublishManager::ResolveIconPath(const String& icon)
    {
      if (!icon.empty())
      {
        // An absolute path replaces the project folder, a relative one is added to it.
        const Workspace& workspace = *GetApp()->m_workspace;
        const Path project         = Path(workspace.GetActiveWorkspace()) / workspace.GetActiveProject().name;
        String file                = PathToString(project / icon);
        UnixifyPath(file);

        if (CheckSystemFile(file))
        {
          return file;
        }

        TK_WRN("The icon '%s' of the project is missing, the icon of the engine is used.", file.c_str());
      }

      return TexturePath(ConcatPaths({"Icons", "app.png"}), true);
    }

    String PublishManager::ConstructPublishArgs(PublishPlatform platform, PublishConfig publishConfig, bool packOnly)
    {
      // Project name for publishing.
      String publishArguments  = GetApp()->m_workspace->GetActiveProject().name + '\n';

      // Workspace for publishing resources.
      publishArguments        += GetApp()->m_workspace->GetActiveWorkspace() + '\n';

      // App name for publishing. A plugin build keeps the folder of the plugin in m_appName.
      const String& appName    = platform == PublishPlatform::Android ? m_android.appName : m_appName;
      publishArguments += appName.empty() ? GetApp()->m_workspace->GetActiveProject().name + '\n' : appName + '\n';

      // Try deploying the app after publishing. Try running the app.
      publishArguments += std::to_string((int) m_android.deployAfterBuild) + '\n';

      // Min sdk for mobile publish.
      publishArguments += std::to_string(m_android.minSdk) + '\n';

      // Max sdk for mobile publish.
      publishArguments += std::to_string(m_android.maxSdk) + '\n';

      // Mobile app orientation.
      publishArguments += std::to_string((int) m_android.oriantation) + '\n';

      // Android ABI.
      publishArguments += std::to_string((int) m_android.abi) + '\n';

      // Publish platform.
      publishArguments += std::to_string((int) platform) + '\n';

      // Icon for the app.
      publishArguments += ResolveIconPath(m_android.icon);
      publishArguments += '\n';

      // Debug / Release / Release With Debug Info
      publishArguments += std::to_string((int) publishConfig) + '\n';

      // Only pack the resources.
      publishArguments += std::to_string((int) packOnly) + '\n';

      return publishArguments;
    }

  } // namespace Editor
} // namespace ToolKit
