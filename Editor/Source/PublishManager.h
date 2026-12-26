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

    enum class PublishConfig
    {
      Debug   = 0, // Debug build
      Develop = 1, // Release build
      Deploy  = 2  // Release build with calling packer
    };

    enum class PublishPlatform
    {
      Web,
      Windows,
      Linux,
      Android,
      GamePlugin,
      EditorPlugin
    };

    enum class AndroidABI
    {
      All,
      ArmeabiV7a,
      Arm64V8a,
      X86,
      X86_64
    };

    enum class MobileOriantation
    {
      Undefined,
      Landscape,
      Portrait
    };

    /**
     * The settings of the Android Build window. They belong to the project, which keeps them in its
     * Config/Editor.settings.
     */
    struct AndroidPublishSettings
    {
      /** Name under the launcher icon. Empty means the name of the project. */
      String appName;

      /** Image of the launcher icon, relative to the project folder if it is in there. Empty means the engine's. */
      String icon;

      int minSdk                    = 27;
      int maxSdk                    = 34;
      MobileOriantation oriantation = MobileOriantation::Undefined;
      AndroidABI abi                = AndroidABI::Arm64V8a;
      bool deployAfterBuild         = true;
    };

    class TK_EDITOR_API PublishManager
    {
     public:
      void Publish(PublishPlatform platform, PublishConfig publishConfig, bool isAsync = true);
      void Pack();

      /** Writes the publish settings of the project under the Settings node of its Editor.settings. */
      void SerializeSettings(XmlDocument* doc, XmlNode* settings) const;

      /** Reads what SerializeSettings writes. Everything that is not in there gets its default. */
      void DeSerializeSettings(XmlNode* settings);

      /** Turns the path of an image into the form AndroidPublishSettings::icon keeps. */
      static String MakeIconPath(const String& file);

      /** Full path of the given AndroidPublishSettings::icon, the engine's icon if it is empty or missing. */
      static String ResolveIconPath(const String& icon);

     private:
      String ConstructPublishArgs(PublishPlatform platform, PublishConfig publishConfig, bool packOnly);

      /**
       * The command line for the Packer, built from the Publish -> Packer settings.
       *
       * The Packer has no opinion of its own any more: this adds --pack when the setting for the
       * config says pack, and --no-compress when the images should ship as they are.
       */
      StringArray PackerCommand(const String& packerPath, PublishConfig publishConfig, bool packOnly) const;

     public:
      AndroidPublishSettings m_android;
      String m_appName;
      String m_pluginName;
      bool m_isBuilding = false;
    };

  } // namespace Editor
} // namespace ToolKit
