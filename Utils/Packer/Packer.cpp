/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include <Animation.h>
#include <Common/PlatformHelper.h>
#include <FileManager.h>
#include <Image.h>
#include <Material.h>
#include <RenderSystem.h>
#include <SDL.h>
#include <Texture.h>
#include <Threads.h>
#include <ToolKit.h>
#include <Types.h>
#include <Util.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <chrono>
#include <mutex>
#include <thread>

namespace ToolKit
{

  // Same enum that is inside Editor::PublisManager
  enum class PublishConfig
  {
    Debug   = 0, // Debug build
    Develop = 1, // Release build with debug info, profile.
    Deploy  = 2  // Release build with calling packer
  };

  static String activeProjectName;
  static String workspacePath;

  StringArray messages;

  enum class PublishPlatform
  {
    Web,
    Windows,
    Linux,
    Android,
    GamePlugin,
    EditorPlugin
  };

  enum Oriantation
  {
    Undefined,
    Landscape,
    Portrait
  };

  enum class AndroidABI
  {
    All        = 0,
    ArmeabiV7a = 1,
    Arm64V8a   = 2,
    X86        = 3,
    X86_64     = 4
  };

  class Packer
  {
   public:
    int Publish();
    int WindowsPublish();
    int LinuxPublish();
    int WebPublish();
    int AndroidPublish();
    int PluginPublish();

    void SetAndroidOptions();
    void AndroidPrepareIcon();
    /**
     * Installs the built apk on the connected device and starts it.
     * @return Whether the install went through; the launch runs on its own and is not waited for.
     */
    bool AndroidRunOnPhone(bool isAPKUnsigned);
    int PackResources();

    /** Path of the pak this publish produces. */
    String PakPath() const;

    /** Path of the file that carries the hash of the pak, next to the pak and in the assets. */
    String PakHashPath() const;

    /** Hashes the finished pak and writes the result next to it, so it can travel with the assets. */
    void WritePakHash() const;

    /**
     * Refreshes the pak and its fingerprint where the Android build reads them, when the project has an
     * Android folder at all.
     *
     * A pack that stops at the pak - the pack only mode scripts use - used to leave both behind, which is
     * how an APK came to ship a current pak next to the previous fingerprint: the app compares the
     * fingerprint, concluded it already had the pak, and kept rendering the scene from before the change.
     */
    void RefreshAndroidAssets();

    /**
     * Checks the error code and returns true if there is an error.
     * Also reports the message to console in case of error.
     */
    bool CheckErrorReturn(String message);

    void RestoreWorkingDirectory();

   public:
    /** Just packs the resources. Does not perform publishing. */
    bool m_onlyPack = false;

    /**
     * Packs the resources before publishing, whatever the config says. Pass --pack.
     *
     * Without it a Debug or Develop publish ships the pak already on disk, which keeps development
     * iterations fast; Deploy and a missing pak pack either way.
     */
    bool m_forcePack = false;

    /**
     * Encodes the images the pack meets that are still in an uncompressed format (see
     * FileManager::SetPackCompressionOptions). On by default: a shipped pak has no reason to carry a
     * raw PNG atlas. Pass --no-compress to pack the files as they are.
     */
    bool m_compressTextures = true;

    /**
     * Width of the pool the textures are encoded on. 0 keeps the bulk pool's own size, which
     * WorkerManager derives from the machine; --threads N overrides it for one run.
     */
    int m_packThreads = 0;

    String m_icon;
    String m_appName;
    int m_minSdk            = 27;
    int m_maxSdk            = 32;
    bool m_deployAfterBuild = false;
    PublishConfig m_publishConfig;
    PublishPlatform m_platform = PublishPlatform::Android;
    String m_toolkitPath;
    String m_templateGameFolderPath;
    Oriantation m_oriantation;
    AndroidABI m_androidABI = AndroidABI::All; // Default to All

    std::error_code m_errorCode;
    Path m_workingDirectory;
  };

  namespace
  {
    /**
     * Hash of the finished pak, which is the only thing that has to be identified: it is what ships
     * and what the app compares against the pak it unpacked last time. FNV-1a, 64 bit, over the
     * bytes - a 16 MB read per publish, against the seconds packing already costs.
     */
    uint64 HashFile(const String& path)
    {
      uint64 hash = 1469598103934665603ull;
      const auto fold = [&hash](const void* data, size_t size)
      {
        const ubyte* bytes = (const ubyte*) data;
        for (size_t i = 0; i < size; i++)
        {
          hash ^= bytes[i];
          hash *= 1099511628211ull;
        }
      };

      std::ifstream file(path.c_str(), std::ios::binary);
      if (!file)
      {
        return hash;
      }

      std::vector<char> buffer(1 << 20);
      while (file)
      {
        file.read(buffer.data(), (std::streamsize) buffer.size());
        const std::streamsize read = file.gcount();
        if (read > 0)
        {
          fold(buffer.data(), (size_t) read);
        }
      }

      return hash;
    }

    String HexHash(uint64 hash)
    {
      char buffer[17] = {};
      snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long) hash);
      return String(buffer);
    }
  } // namespace

  String Packer::PakPath() const { return ConcatPaths({ResourcePath(), "..", TKResourcePak}); }

  String Packer::PakHashPath() const { return PakPath() + ".hash"; }

  void Packer::WritePakHash() const
  {
    const String pakPath = PakPath();
    if (!CheckSystemFile(pakPath))
    {
      return;
    }

    GetFileManager()->WriteAllText(PakHashPath(), HexHash(HashFile(pakPath)));
  }

  void Packer::RefreshAndroidAssets()
  {
    const String projectName = activeProjectName;
    if (projectName.empty())
    {
      return;
    }

    const String assetsPath = ConcatPaths({workspacePath, projectName, "Android/app/src/main/assets"});
    if (!CheckSystemFile(assetsPath))
    {
      // No Android folder in this project: nothing to keep in step.
      return;
    }

    const std::filesystem::copy_options copyOption = std::filesystem::copy_options::overwrite_existing;

    const String pakPath                           = PakPath();
    const String assetsPakPath                     = ConcatPaths({assetsPath, TKResourcePak});
    const String assetsHashPath                    = ConcatPaths({assetsPath, TKResourcePak + ".hash"});

    std::filesystem::copy(pakPath, assetsPakPath, copyOption, m_errorCode);
    if (CheckErrorReturn("Copy " + pakPath + " and " + assetsPakPath))
    {
      return;
    }

    if (CheckSystemFile(PakHashPath()))
    {
      std::filesystem::copy(PakHashPath(), assetsHashPath, copyOption, m_errorCode);
      CheckErrorReturn("Copy " + PakHashPath() + " and " + assetsHashPath);
    }
  }

  int Packer::PackResources()
  {
    String projectName = activeProjectName;
    if (projectName.empty())
    {
      TK_ERR("No project is loaded.");
      return -1;
    }

    // The images Import did not produce (a project older than KTX2, or a texture dropped into
    // Resources by hand) are encoded here, into the pak only: the project on disk is never touched.
    FileManager* fileManager = GetFileManager();
    if (m_compressTextures)
    {
      TextureCompressionOptions options;
      options.Format  = TextureCompressionOptions::Codec::ETC1S;
      options.Quality = 75;
      fileManager->SetPackCompressionOptions(options);

      // The encode runs on the engine's bulk pool; --threads only changes its width for this run.
      ThreadPool& bulkPool = GetWorkerManager()->GetPool(WorkerManager::BulkPool);
      if (m_packThreads > 0)
      {
        bulkPool.set_num_threads((unsigned int) m_packThreads);
      }

      TK_LOG("Packing textures on %u bulk thread(s).", bulkPool.get_num_threads());
    }
    else
    {
      fileManager->DisablePackCompression();
    }

    int packResult = fileManager->PackResources();
    if (packResult != 0)
    {
      return packResult;
    }

    const FileManager::PackCompressionStats stats = fileManager->GetPackCompressionStats();
    if (stats.Encoded > 0 || stats.Failed > 0)
    {
      TK_LOG("Packed %d texture(s) compressed: %llu KB -> %llu KB (%d failed, packed as they are).",
             stats.Encoded,
             stats.InputBytes / 1024,
             stats.OutputBytes / 1024,
             stats.Failed);
    }
    else if (m_compressTextures)
    {
      TK_LOG("Packed no uncompressed textures; every image was already a KTX2 container.");
    }

    return 0;
  }

  bool Packer::CheckErrorReturn(String message)
  {
    if (m_errorCode)
    {
      TK_ERR("%s %s", m_errorCode.message().c_str(), message.c_str());
      RestoreWorkingDirectory();
      return true;
    }

    return false;
  }

  void Packer::RestoreWorkingDirectory()
  {
    if (!m_workingDirectory.empty())
    {
      std::filesystem::current_path(m_workingDirectory, m_errorCode);
      if (m_errorCode)
      {
        TK_ERR("%s\n", m_errorCode.message().c_str(), "Rolling back the working directory failed.");
        TK_ERR("%s\n", "******** PLEASE RESTART THE EDITOR ********");
      }
    }
  }

  int Packer::Publish()
  {
    // Packing is decided by the caller, not by the config: the editor passes --pack when its
    // Publish -> Packer setting for this config says so (Pack on Debug / Develop / Deploy), and
    // scripts pass it when they want a fresh pak. --pack, --only-pack and the --pack that a "Pack
    // Resources" run always sends are the whole rule; a publish without it ships the pak on disk.
    const bool isPlugin = m_platform == PublishPlatform::EditorPlugin || m_platform == PublishPlatform::GamePlugin;
    const bool wantPack = m_forcePack || m_onlyPack;

    if (!isPlugin)
    {
      if (wantPack)
      {
        const int packResult = PackResources();
        if (packResult != 0)
        {
          return packResult;
        }

        // The fingerprint is written here and not only after the publish: a pack that stops at the pak used to
        // leave the previous one behind, and the app trusts it to decide whether the pak it unpacked is the
        // one this build ships.
        WritePakHash();

        if (m_onlyPack)
        {
          // Nothing else runs in this mode, so the copy the Android build reads has to be refreshed here.
          RefreshAndroidAssets();
          return 0;
        }
      }
      else
      {
        const bool pakExists = CheckSystemFile(PakPath());
        TK_LOG("Packing skipped (no --pack for this publish), shipping the existing pak.\n");

        if (!pakExists)
        {
          TK_WRN("There is no pak to ship: this build will start without resources. Turn on Pack for "
                 "this config under Projects -> Publish -> Packer, or pass --pack.");
        }
      }

      // The pak is the identity of what ships, packed this run or left over from an earlier one.
      // This hash goes into the assets beside it and the app compares it with the one it stored next
      // to the pak it unpacked, so a rebuild that changes nothing does not cost a 16 MB copy.
      WritePakHash();
    }

    switch (m_platform)
    {
      case PublishPlatform::Web:
        return WebPublish();
        break;
      case PublishPlatform::Windows:
        return WindowsPublish();
        break;
      case PublishPlatform::Linux:
        return LinuxPublish();
        break;
      case PublishPlatform::Android:
        return AndroidPublish();
      case PublishPlatform::EditorPlugin:
      case PublishPlatform::GamePlugin:
        return PluginPublish();
      default:
        TK_ERR("Unknown publish platform: %i\n", (int) m_platform);
        return -1;
    }
  }

  int Packer::WindowsPublish()
  {
    TK_LOG("Building for Windows\n");
    m_workingDirectory            = std::filesystem::current_path();

    Path projectDir               = ConcatPaths({ResourcePath(), ".."});
    projectDir                    = projectDir.lexically_normal();
    String projectDirStr          = projectDir.string();
    projectDirStr                 = projectDirStr.substr(0, projectDirStr.size() - 1);

    // Move files to publish directory
    const String publishDirectory = ConcatPaths({projectDirStr, "Publish", "Windows"});
    const String publishConfigDir = ConcatPaths({publishDirectory, "Config"});

    // Create directories. publishDirectory is the cmake --install --prefix; the
    // Bin/ subdir under it is created by the install rules (DESTINATION Bin), so
    // we only need the root + Config/ here.
    std::filesystem::create_directories(publishDirectory, m_errorCode);
    if (CheckErrorReturn("Creating directory " + publishDirectory))
    {
      return -1;
    }

    std::filesystem::create_directories(publishConfigDir, m_errorCode);
    if (CheckErrorReturn("Creating directory " + publishConfigDir))
    {
      return -1;
    }

    // Run cmake for Windows build
    String buildConfig;
    if (m_publishConfig == PublishConfig::Debug)
    {
      buildConfig = "Debug";
    }
    else if (m_publishConfig == PublishConfig::Develop)
    {
      buildConfig = "RelWithDebInfo";
    }
    else
    {
      buildConfig = "Release";
    }

    Path newWorkDir = Path(ConcatPaths({ResourcePath(), ".."})).lexically_normal();
    std::filesystem::current_path(newWorkDir, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + newWorkDir.string()))
    {
      return -1;
    }

    int winBuildCompileResult = -1;
    String cmd = "cmake -S . -B ./Intermediate/Windows -A x64 -DTK_PLATFORM=Windows -DCMAKE_BUILD_TYPE=" + buildConfig;
    winBuildCompileResult = std::system(cmd.c_str());
    if (winBuildCompileResult != 0)
    {
      TK_ERR("Cmake configure failed: %s\n", cmd.c_str());
      return -1;
    }

    cmd                   = "cmake --build ./Intermediate/Windows --config " + buildConfig;
    winBuildCompileResult = std::system(cmd.c_str());
    if (winBuildCompileResult != 0)
    {
      TK_ERR("Cmake build failed: %s\n", cmd.c_str());
      return -1;
    }

    // Install the self-contained bundle (exe + libToolKit + SDL2 + imgui, with
    // $ORIGIN RPATH) into <publishDirectory>/Bin. The install rules live in the
    // game's CMakeLists.txt and pick the matching per-config DLL set. Run while
    // cwd is still the project root so ./Intermediate/Windows resolves.
    cmd = "cmake --install ./Intermediate/Windows --config " + buildConfig + " --prefix \"" + publishDirectory + "\"";
    winBuildCompileResult = std::system(cmd.c_str());
    if (winBuildCompileResult != 0)
    {
      TK_ERR("Cmake install failed: %s\n", cmd.c_str());
      return -1;
    }

    std::filesystem::current_path(m_workingDirectory, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + m_workingDirectory.string()))
    {
      return -1;
    }

    const String pakFile                = ConcatPaths({projectDirStr, TKResourcePak});
    const String engineSettingsPath     = ConcatPaths({projectDirStr, "Config", "Windows", "Engine.settings"});
    const String destEngineSettingsPath = ConcatPaths({publishConfigDir, "Engine.settings"});

    TK_LOG("Windows build done, moving files\n");

    // Copy pak
    std::filesystem::copy(pakFile, publishDirectory, std::filesystem::copy_options::overwrite_existing, m_errorCode);
    if (CheckErrorReturn("Copy " + TKResourcePak + " to " + publishDirectory))
    {
      return -1;
    }

    // Copy engine settings
    std::filesystem::copy(engineSettingsPath,
                          destEngineSettingsPath,
                          std::filesystem::copy_options::overwrite_existing,
                          m_errorCode);

    if (CheckErrorReturn("Copy Engine.settings to " + engineSettingsPath))
    {
      return -1;
    }

    // Tell user about where the location of output files is
    TK_SUCCESS("Building for WINDOWS has been completed successfully.\n");
    TK_LOG("Output files location: %s\n", std::filesystem::absolute(publishDirectory).string().c_str());

    PlatformHelpers::OpenExplorer(publishDirectory);
    return 0;
  }

  int Packer::LinuxPublish()
  {
    TK_LOG("Building for Linux\n");
    m_workingDirectory = std::filesystem::current_path();

    // Run cmake for Linux build
    String buildConfig;
    if (m_publishConfig == PublishConfig::Debug)
    {
      buildConfig = "Debug";
    }
    else if (m_publishConfig == PublishConfig::Develop)
    {
      buildConfig = "RelWithDebInfo";
    }
    else
    {
      buildConfig = "Release";
    }

    Path projectDir               = Path(ConcatPaths({ResourcePath(), ".."})).lexically_normal();
    String projectDirStr          = projectDir.string();
    projectDirStr                 = projectDirStr.substr(0, projectDirStr.size() - 1);

    const String publishDirectory = ConcatPaths({projectDirStr, "Publish", "Linux"});
    const String publishConfigDir = ConcatPaths({publishDirectory, "Config"});

    // Create directories. publishDirectory is the cmake --install --prefix; the
    // Bin/ subdir under it is created by the install rules (DESTINATION Bin), so
    // we only need the root + Config/ here.
    std::filesystem::create_directories(publishDirectory, m_errorCode);
    if (CheckErrorReturn("Creating directory " + publishDirectory))
    {
      return -1;
    }
    std::filesystem::create_directories(publishConfigDir, m_errorCode);
    if (CheckErrorReturn("Creating directory " + publishConfigDir))
    {
      return -1;
    }

    Path newWorkDir = Path(ConcatPaths({ResourcePath(), ".."})).lexically_normal();
    std::filesystem::current_path(newWorkDir, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + newWorkDir.string()))
    {
      return -1;
    }

    String cmd = "cmake -S . -B ./Intermediate/Linux -DTK_PLATFORM=Linux -DCMAKE_BUILD_TYPE=" + buildConfig;
    if (!m_toolkitPath.empty())
    {
      cmd += " -DTOOLKIT_DIR=\"" + m_toolkitPath + "\"";
    }
    int compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake configure failed: %s\n", cmd.c_str());
      return -1;
    }

    cmd        = "cmake --build ./Intermediate/Linux --config " + buildConfig;
    compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake build failed: %s\n", cmd.c_str());
      return -1;
    }

    // Install the self-contained bundle (exe + libToolKit + libimgui + the SDL2
    // SONAME, all with $ORIGIN RPATH) into <publishDirectory>/Bin. The install
    // rules live in the game's CMakeLists.txt. Single-config generator, so no
    // --config. Run while cwd is still the project root.
    cmd        = "cmake --install ./Intermediate/Linux --prefix \"" + publishDirectory + "\"";
    compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake install failed: %s\n", cmd.c_str());
      return -1;
    }

    std::filesystem::current_path(m_workingDirectory, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + m_workingDirectory.string()))
    {
      return -1;
    }

    const String pakFile            = ConcatPaths({projectDirStr, TKResourcePak});
    const String engineSettingsPath = ConcatPaths({projectDirStr, "Config", "Linux", "Engine.settings"});
    const String destEngineSettings = ConcatPaths({publishConfigDir, "Engine.settings"});

    TK_LOG("Linux build done, moving files\n");

    // Copy pak
    std::filesystem::copy(pakFile, publishDirectory, std::filesystem::copy_options::overwrite_existing, m_errorCode);
    if (CheckErrorReturn("Copy " + TKResourcePak + " to " + publishDirectory))
    {
      return -1;
    }

    // Copy engine settings
    std::filesystem::copy(engineSettingsPath,
                          destEngineSettings,
                          std::filesystem::copy_options::overwrite_existing,
                          m_errorCode);
    if (CheckErrorReturn("Copy Engine.settings to " + engineSettingsPath))
    {
      return -1;
    }

    TK_SUCCESS("Building for LINUX has been completed successfully.\n");
    TK_LOG("Output files location: %s\n", std::filesystem::absolute(publishDirectory).string().c_str());

    PlatformHelpers::OpenExplorer(publishDirectory);
    return 0;
  }

  void Packer::AndroidPrepareIcon()
  {
    String assetsPath  = NormalizePath("Android/app/src/main/res");
    String projectName = activeProjectName;
    String resLocation = ConcatPaths({workspacePath, projectName, assetsPath});

    TK_LOG("Preparing Icons\n");
    int refWidth, refHeight, refComp;
    unsigned char* refImage = ImageLoad(m_icon.c_str(), &refWidth, &refHeight, &refComp, 0);
    if (refImage == nullptr)
    {
      TK_LOG("Can not load icon image!\n");
      return;
    }

    // search each folder in res folder and find icons, replace that icons with new ones
    for (const auto& entry : std::filesystem::directory_iterator(resLocation))
    {
      if (!entry.is_directory())
      {
        continue;
      }

      for (auto& file : std::filesystem::directory_iterator(entry))
      {
        String name;
        String extension;
        String path = file.path().string();
        DecomposePath(path, nullptr, &name, &extension);
        // if this is image replace with new one, don't touch if this is background image
        if (name.find("background") == std::string::npos && extension == ".png")
        {
          int width, height, comp;
          // get the image that we want to replace
          unsigned char* img = ImageLoad(path.c_str(), &width, &height, &comp, 0);
          assert(img && "cannot load android icon");
          int res;
          res = ImageResize(refImage, refWidth, refHeight, 0, img, width, height, 0, comp);
          assert(res && "cannot resize android icon");
          // write resized image
          res = WritePNG(path.c_str(), width, height, comp, img, 0);
          assert(res && "cannot write to android icon");
          ImageFree(img);
        }
      }
    }
    ImageFree(refImage);
  }

  bool Packer::AndroidRunOnPhone(bool isAPKUnsigned)
  {
    // adb path is in: 'android-sdk/platform-tools'
    const char* sdkEnv = getenv("ANDROID_HOME");
    if (sdkEnv == nullptr)
    {
      // ANDROID_SDK_ROOT is the older name, still exported by some setups.
      sdkEnv = getenv("ANDROID_SDK_ROOT");
    }

    String sdkPath = sdkEnv != nullptr ? String(sdkEnv) : String();
    if (sdkPath.empty())
    {
      // Deploying was asked for, so not being able to is a failed publish, not a warning that scrolls
      // away with a console that closes on success.
      TK_ERR("ANDROID_HOME environment variable is not set, the apk can not be installed.\n");
      return false;
    }

    m_workingDirectory = std::filesystem::current_path();
    std::filesystem::current_path(ConcatPaths({sdkPath, "platform-tools"}), m_errorCode);

    TK_LOG("Trying to execute the app on your phone...\n");

    // The working directory is platform-tools, so the binary is reachable
    // without touching $PATH. cmd.exe searches the current directory for a
    // bare name; posix_spawnp does not, so the POSIX branch names the binary
    // relative to it.
#ifdef _WIN32
    const String adbExecutable = "adb";
#else
    const String adbExecutable = "./adb";
#endif

    // Any non zero status is a failure. Only 1 used to count, which is adb's own code for most errors
    // but not for a missing binary or a process that could not be started.
    const auto checkIfFailedFn = [this](int execResult, const String& command) -> bool
    {
      if (execResult != 0)
      {
        TK_ERR("%s command failed! exec result: %i\n", command.c_str(), execResult);
        TK_WRN("Make sure that an android device is connected to your PC and authorized (adb devices).\n");
        TK_WRN("A signature mismatch (INSTALL_FAILED_UPDATE_INCOMPATIBLE) needs the old app uninstalled.\n");

        RestoreWorkingDirectory();
        return true;
      }

      return false;
    };

    String apkPath        = NormalizePath("Android/app/build/outputs/apk");

    String buildType      = m_publishConfig == PublishConfig::Debug ? "debug" : "release";
    apkPath               = ConcatPaths({apkPath, buildType});

    String releaseApkFile = isAPKUnsigned ? "app-release-unsigned.apk" : "app-release.apk";

    apkPath = ConcatPaths({apkPath, m_publishConfig == PublishConfig::Debug ? "app-debug.apk" : releaseApkFile});

    String projectName = activeProjectName;
    String apkLocation = ConcatPaths({workspacePath, projectName, apkPath});
    String packageName = "com.otyazilim.toolkit." + projectName + "/com.otyazilim.toolkit.ToolKitActivity";

    // The install runs in the packer's own console. A console of its own closed the moment adb exited,
    // and took adb's reason for a failed "Performing Streamed Install" with it.
    int execResult;
    execResult = PlatformHelpers::SysComExec({adbExecutable, String("install"), apkLocation}, false, false, nullptr);
    if (checkIfFailedFn(execResult, "adb install " + apkLocation))
    {
      return false;
    }

    execResult = PlatformHelpers::SysComExec(
        {adbExecutable, String("shell"), String("am"), String("start"), String("-n"), packageName},
        true,
        true,
        nullptr);
    if (checkIfFailedFn(execResult, "adb shell am start -n " + packageName))
    {
      return false;
    }

    RestoreWorkingDirectory();
    return true;
  }

  void Packer::SetAndroidOptions()
  {
    TK_LOG("Editing Build Gradle\n");
    String projectName     = activeProjectName;
    String applicationName = m_appName;
    String mainPath        = NormalizePath("Android/app");

    // get file from template
    String gradleFileText  = GetFileManager()->ReadAllText(
        std::filesystem::absolute(ConcatPaths({m_templateGameFolderPath, mainPath, "build.gradle"})).string());

    // replace template values with our settings
    ReplaceFirstStringInPlace(gradleFileText, "minSdkVersion 19", "minSdkVersion " + std::to_string(m_minSdk));
    ReplaceFirstStringInPlace(gradleFileText, "maxSdkVersion 34", "maxSdkVersion " + std::to_string(m_maxSdk));
    ReplaceFirstStringInPlace(gradleFileText, "compileSdkVersion 33", "compileSdkVersion " + std::to_string(m_maxSdk));
    ReplaceFirstStringInPlace(gradleFileText, "__TK_NAMESPACE__", "com.otyazilim.toolkit." + projectName);

    String oriantationNames[3] {"fullSensor", "landscape", "portrait"};
    ReplaceFirstStringInPlace(gradleFileText, "__ACTIVITY_ORIENTATION__", oriantationNames[(int) m_oriantation]);
    ReplaceFirstStringInPlace(gradleFileText, "__GAME_NAME__", m_appName);

    // Add ABI-specific configuration
    String abiNames[4] {"'armeabi-v7a'", "'arm64-v8a'", "'x86'", "'x86_64'"};
    int abiCount = 4;
    String abis;
    if (m_androidABI == AndroidABI::All)
    {
      for (int i = 0; i < abiCount - 1; i++)
      {
        abis += abiNames[i] + ",";
      }
      abis += abiNames[abiCount - 1];
    }
    else
    {
      abis = abiNames[(int) m_androidABI - 1];
    }

    ReplaceFirstStringInPlace(gradleFileText, "__ANDROID_ABI__", abis);

    String mainLocation = ConcatPaths({workspacePath, projectName, mainPath});
    String gradleLoc    = ConcatPaths({mainLocation, "build.gradle"});

    GetFileManager()->WriteAllText(gradleLoc, gradleFileText);
  }

  int Packer::AndroidPublish()
  {
    TK_LOG("Building for android\n");
    Path m_workingDirectory = std::filesystem::current_path();

    String projectName      = activeProjectName;
    if (projectName.empty())
    {
      TK_ERR("No project is loaded.\n");
      return -1;
    }

    const String assetsPath           = NormalizePath("Android/app/src/main/assets");
    const String projectLocation      = ConcatPaths({workspacePath, projectName});
    const String sceneResourcesPath   = ConcatPaths({projectLocation, TKResourcePak});
    const String androidResourcesPath = ConcatPaths({projectLocation, assetsPath, TKResourcePak});
    // The project's own Config/Android/Engine.settings wins over the engine's default, the way the
    // Windows and Linux publishes already work. Taking only the engine's copy meant a project could not
    // change its graphics settings at all on Android - msaa, shadows, texture quality all came from the
    // engine's defaults no matter what the project asked for, and nothing said so.
    String engineSettingsPath         = ConcatPaths({projectLocation, "Config", "Android", "Engine.settings"});
    if (!CheckSystemFile(engineSettingsPath))
    {
      engineSettingsPath = ConcatPaths({ResourcePath(), "..", "Config", "Android", "Engine.settings"});
    }

    const String destEngineSettingsPath = ConcatPaths({projectLocation, assetsPath, "Config", "Engine.settings"});

    const std::filesystem::copy_options copyOption = std::filesystem::copy_options::overwrite_existing;

    std::filesystem::copy(sceneResourcesPath, androidResourcesPath, copyOption, m_errorCode);
    if (CheckErrorReturn("Copy " + sceneResourcesPath + " and " + androidResourcesPath))
    {
      return -1;
    }

    // The fingerprint travels with the pak so the app can tell the pak it unpacked last time from the
    // one this APK ships, without hashing 16 MB at every start.
    const String sceneHashPath   = sceneResourcesPath + ".hash";
    const String androidHashPath = androidResourcesPath + ".hash";
    if (CheckSystemFile(sceneHashPath))
    {
      std::filesystem::copy(sceneHashPath, androidHashPath, copyOption, m_errorCode);
      if (CheckErrorReturn("Copy " + sceneHashPath + " and " + androidHashPath))
      {
        return -1;
      }
    }

    std::filesystem::copy(engineSettingsPath, destEngineSettingsPath, copyOption, m_errorCode);
    if (CheckErrorReturn("Copy " + engineSettingsPath + " and " + destEngineSettingsPath))
    {
      return -1;
    }

    SetAndroidOptions();

    String androidPath = ConcatPaths({projectLocation, "Android"});
    std::filesystem::current_path(androidPath, m_errorCode);
    if (CheckErrorReturn("Setting current path to " + androidPath))
    {
      return -1;
    }

    AndroidPrepareIcon();

    TK_LOG("Building android apk, Gradle scripts running...\n");
    String buildType     = m_publishConfig == PublishConfig::Debug ? "debug" : "release";

    // clean apk output directory
    String buildLocation = ConcatPaths({projectLocation, "Android/app/build/outputs/apk"});

    if (!CheckSystemFile(buildLocation))
    {
      std::filesystem::create_directories(buildLocation, m_errorCode);
      if (CheckErrorReturn("Creating directory " + buildLocation))
      {
        return -1;
      }
    }

    for (auto& folder : std::filesystem::directory_iterator(buildLocation))
    {
      if (!folder.is_directory())
      {
        continue;
      }

      if (folder.path().filename().string() != buildType)
      {
        continue;
      }

      for (auto& file : std::filesystem::directory_iterator(folder))
      {
        if (file.is_directory())
        {
          continue;
        }

        std::filesystem::remove(file);
      }
    }

    // use "gradlew bundle" command to build .aab project or use "gradlew assemble" to release build
    const String gradleTask = m_publishConfig == PublishConfig::Debug ? "assembleDebug" : "assembleRelease";

    // The wrapper is a batch file on Windows and a POSIX shell script
    // everywhere else. Windows names it with its path: cmd.exe looks a bare
    // name up in the current directory only while
    // NoDefaultCurrentDirectoryInExePath is unset, and a shell that sets it
    // reported "'gradlew' is not recognized". Off Windows it goes through sh:
    // the exec bit is not part of a checkout made on Windows, so "./gradlew"
    // alone fails with "Permission denied" while "sh ./gradlew" always runs.
#ifdef _WIN32
    String command = ".\\gradlew.bat " + gradleTask;
#else
    String command = "sh ./gradlew " + gradleTask;
#endif

    int compileResult = std::system(command.c_str());
    if (compileResult != 0)
    {
      TK_ERR("Android build failed.\n");
      return -1;
    }

    buildLocation      = ConcatPaths({buildLocation, buildType});

    bool apkIsUnsigned = false;
    // See if the apk is unsigned or not
    if (CheckSystemFile(ConcatPaths({buildLocation, "app-release-unsigned.apk"})))
    {
      apkIsUnsigned = true;
    }

    const String publishDirStr   = ConcatPaths({ResourcePath(), "..", "Publish", "Android"});
    const String apkName         = m_publishConfig == PublishConfig::Debug ? "app-debug.apk"
                                   : apkIsUnsigned                         ? "app-release-unsigned.apk"
                                                                           : "app-release.apk";

    const String apkPathStr      = ConcatPaths({buildLocation, apkName});

    projectName                  = m_appName;
    projectName                 += m_publishConfig == PublishConfig::Debug ? "_debug.apk" : "_release.apk";

    const String publishApkPath  = ConcatPaths({publishDirStr, projectName});

    // Create directories
    std::filesystem::create_directories(publishDirStr, m_errorCode);
    if (CheckErrorReturn("Creating directory " + publishDirStr))
    {
      return -1;
    }

    std::filesystem::copy(apkPathStr, publishApkPath, std::filesystem::copy_options::overwrite_existing, m_errorCode);
    if (CheckErrorReturn("Copy " + apkPathStr + " and " + publishApkPath))
    {
      return -1;
    }

    // Tell user about where the location of output files is
    TK_SUCCESS("Building for ANDROID has been completed successfully.\n");
    TK_LOG("Output files location: %s\n", std::filesystem::absolute(publishDirStr).string().c_str());

    PlatformHelpers::OpenExplorer(publishDirStr);

    if (compileResult != 0)
    {
      TK_ERR("Compiling failed.\n");
      return -1;
    }

    std::filesystem::current_path(m_workingDirectory, m_errorCode); // set work directory back
    if (CheckErrorReturn("Setting current directory to " + m_workingDirectory.string()))
    {
      return -1;
    }

    // A failed deploy fails the publish, so the console stays open on it and the editor reports it.
    if (m_deployAfterBuild && !AndroidRunOnPhone(apkIsUnsigned))
    {
      return -1;
    }

    return 0;
  }

  int Packer::PluginPublish()
  {
    TK_LOG("Building for Plugin\n");
    m_workingDirectory = std::filesystem::current_path();

    // Run emscripten for web build.
    String buildConfig;
    if (m_publishConfig == PublishConfig::Debug)
    {
      buildConfig = "Debug";
    }
    else if (m_publishConfig == PublishConfig::Develop)
    {
      buildConfig = "RelWithDebInfo";
    }
    else
    {
      buildConfig = "Release";
    }

    // Switch to cmake directory for the game build.
    Path newWorkDir = Path(ConcatPaths({ResourcePath(), ".."})).lexically_normal();
    if (m_platform == PublishPlatform::EditorPlugin)
    {
      newWorkDir = m_appName;
    }

    std::filesystem::current_path(newWorkDir, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + newWorkDir.string()))
    {
      return -1;
    }

    // Compile game / editor plugin.
    // -A x64 is a Visual Studio generator flag; skip it on other platforms.
    // Always tell the project where the engine is (Packer already resolved it
    // from Path.txt), so the project CMake does not need TOOLKIT_DIR in its env.
#ifdef _WIN32
    String cmd = "cmake -S . -B ./Intermediate/Plugin -A x64 -DCMAKE_BUILD_TYPE=" + buildConfig;
#else
    String cmd = "cmake -S . -B ./Intermediate/Plugin -DCMAKE_BUILD_TYPE=" + buildConfig;
#endif
    if (!m_toolkitPath.empty())
    {
      cmd += " -DTOOLKIT_DIR=\"" + m_toolkitPath + "\"";
    }
    int compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake configure failed. %s\n", cmd.c_str());
      return -1;
    }

    cmd        = "cmake --build ./Intermediate/Plugin --config " + buildConfig;
    compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake build failed. %s\n", cmd.c_str());
      return -1;
    }

    std::filesystem::current_path(m_workingDirectory, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + m_workingDirectory.string()))
    {
      return -1;
    }

    TK_SUCCESS("Building for plugin has been completed successfully.\n");
    return 0;
  }

  int Packer::WebPublish()
  {
    TK_LOG("Building for Web\n");
    m_workingDirectory = std::filesystem::current_path();

    // Run emscripten for web build.
    String buildConfig;
    if (m_publishConfig == PublishConfig::Debug)
    {
      buildConfig = "Debug";
    }
    else if (m_publishConfig == PublishConfig::Develop)
    {
      buildConfig = "RelWithDebInfo";
    }
    else
    {
      buildConfig = "Release";
    }

    // Switch to cmake directory for the game build.
    Path newWorkDir = Path(ConcatPaths({ResourcePath(), ".."})).lexically_normal();
    std::filesystem::current_path(newWorkDir, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + newWorkDir.string()))
    {
      return -1;
    }

    // Compile game.
    String cmd     = "emcmake cmake -S . -B ./Intermediate/Web -DTK_CXX_EXTRA:STRING=-pthread -DTK_PLATFORM=Web "
                     "-DCMAKE_BUILD_TYPE=" +
                     buildConfig;

    int compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake configure failed. %s\n", cmd.c_str());
      return -1;
    }

    cmd        = "emmake cmake --build ./Intermediate/Web";
    compileRes = std::system(cmd.c_str());
    if (compileRes != 0)
    {
      TK_ERR("Cmake build failed. %s\n", cmd.c_str());
      return -1;
    }

    std::filesystem::current_path(m_workingDirectory, m_errorCode);
    if (CheckErrorReturn("Setting current directory to " + m_workingDirectory.string()))
    {
      return -1;
    }

    // Move files to a directory
    String projectName      = activeProjectName;
    String publishDirectory = ConcatPaths({ResourcePath(), "..", "Publish", "Web"});
    String firstPart        = ConcatPaths({ResourcePath(), "..", "Codes", "Bin", projectName}) + ".";

    // What emscripten emits depends on its version: the pthread worker bootstrap
    // used to be its own <name>.worker.js while current releases reuse the main
    // <name>.js as the worker script. Require the four files every emscripten
    // bundle has, and take the worker script only when it was emitted.
    String requiredFiles[]  = {firstPart + "data", firstPart + "html", firstPart + "js", firstPart + "wasm"};
    String optionalFiles[]  = {firstPart + "worker.js"};

    std::filesystem::create_directories(publishDirectory, m_errorCode);
    if (CheckErrorReturn("Create directories " + publishDirectory))
    {
      return -1;
    }

    for (int i = 0; i < ArraySize(requiredFiles); i++)
    {
      std::filesystem::copy(requiredFiles[i].c_str(),
                            publishDirectory,
                            std::filesystem::copy_options::overwrite_existing,
                            m_errorCode);

      if (CheckErrorReturn("Copy " + requiredFiles[i] + " to " + publishDirectory))
      {
        return -1;
      }
    }

    for (int i = 0; i < ArraySize(optionalFiles); i++)
    {
      if (!std::filesystem::exists(optionalFiles[i]))
      {
        continue;
      }

      std::filesystem::copy(optionalFiles[i].c_str(),
                            publishDirectory,
                            std::filesystem::copy_options::overwrite_existing,
                            m_errorCode);

      if (CheckErrorReturn("Copy " + optionalFiles[i] + " to " + publishDirectory))
      {
        return -1;
      }
    }

    // Create run script
    std::ofstream runBatchFile(ConcatPaths({publishDirectory, "Run.bat"}).c_str());
    runBatchFile << "emrun ./" + projectName + ".html";
    runBatchFile.close();

    if (CheckErrorReturn("Setting current directory to " + m_workingDirectory.string()))
    {
      return -1;
    }

    // Output user about where are the output files
    TK_SUCCESS("Building for web has been completed successfully.\n");
    TK_LOG("Output files location: %s\n", std::filesystem::absolute(publishDirectory).string().c_str());

    PlatformHelpers::OpenExplorer(publishDirectory);
    return 0;
  }

  int ToolKitMain(int argc, char* argv[])
  {
    // Initialize ToolKit to serialize resources
    Main* g_proxy = new Main();
    Main::SetProxy(g_proxy);

    // Headless mode: use NullBackend (no GPU), dummy SDL video driver.
    // The packer only serializes resources -- it never renders.
    SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    RenderSystem::UseNullBackend();

    g_proxy->PreInit();

    String publishArguments = GetFileManager()->ReadAllText("PublishArguments.txt");
    ReplaceStringInPlace(publishArguments, "\r\n", "\n"); // Normalize new lines.

    StringArray arguments;
    Split(publishArguments, "\n", arguments);

    Packer packer {};
    activeProjectName         = NormalizePath(arguments[0]);
    workspacePath             = NormalizePath(arguments[1]);
    packer.m_appName          = NormalizePath(arguments[2]);
    packer.m_deployAfterBuild = std::atoi(arguments[3].c_str());
    packer.m_minSdk           = std::atoi(arguments[4].c_str());
    packer.m_maxSdk           = std::atoi(arguments[5].c_str());
    packer.m_oriantation      = (Oriantation) std::atoi(arguments[6].c_str());
    packer.m_androidABI       = (AndroidABI) std::atoi(arguments[7].c_str()); // Read ABI value
    packer.m_platform         = (PublishPlatform) std::atoi(arguments[8].c_str());
    packer.m_icon             = arguments[9];
    packer.m_icon             = std::filesystem::absolute(packer.m_icon).string();
    packer.m_publishConfig    = (PublishConfig) std::atoi(arguments[10].c_str());
    packer.m_onlyPack         = std::atoi(arguments[11].c_str());

    // Command line flags. PublishArguments.txt carries the settings; these carry the intent of this
    // particular run.
    //   --pack          pack the resources before publishing
    //   --no-compress   pack the images as they are, without encoding them to KTX2
    //   --threads N     width of the pool the textures are encoded on
    //   --help          print the flags and exit
    for (int i = 1; i < argc; i++)
    {
      const String flag = argv[i];
      if (flag == "--pack" || flag == "-p")
      {
        packer.m_forcePack = true;
      }
      else if (flag == "--no-compress")
      {
        packer.m_compressTextures = false;
      }
      else if (flag == "--threads" && i + 1 < argc)
      {
        packer.m_packThreads = std::max(1, std::atoi(argv[++i]));
      }
      else if (flag == "--help" || flag == "-h")
      {
        // printf, not TK_LOG: the logger is not attached to the console this early, so anything
        // logged here is swallowed.
        printf("Usage: Packer [--pack] [--no-compress] [--threads N]\n");
        printf("  PublishArguments.txt in the working directory holds the publish settings.\n");
        printf("  --pack         pack the resources before publishing, instead of shipping the pak on disk.\n");
        printf("                 A Deploy publish and a publish with no pak pack without it.\n");
        printf("  --no-compress  pack uncompressed images as they are instead of encoding them to KTX2.\n");
        printf("  --threads N    encode on N threads instead of the bulk pool's own width.\n");
        return 0;
      }
    }

    if (packer.m_forcePack)
    {
      printf("Packing requested on the command line.\n");
    }

    // Set resource root to project's Resources folder
    g_proxy->m_resourceRoot   = ConcatPaths({workspacePath, activeProjectName, "Resources"});

    // Resolve the engine root via the per-user config directory (cross-platform).
    // The editor writes the engine's parent directory to Path.txt on startup
    // (Editor/Source/main.cpp), mirroring the logic game-project CMake uses.
    String configDir          = PlatformHelpers::GetUserConfigDir();
    String toolkitPath;
    if (!configDir.empty())
    {
      String pathFile = ConcatPaths({configDir, "ToolKit", "Config", "Path.txt"});
      toolkitPath     = GetFileManager()->ReadAllText(pathFile);
      NormalizePathInplace(toolkitPath);
    }
    packer.m_toolkitPath            = toolkitPath;
    packer.m_templateGameFolderPath = ConcatPaths({toolkitPath, "Templates", "Game"});
    g_proxy->SetConfigPath(ConcatPaths({toolkitPath, "Config"}));

    GetLogger()->SetWriteConsoleFn([](LogType lt, String ms) -> void { printf("%s", ms.c_str()); });

    // Init SDL with dummy driver (no video / GPU required).
    // Only events and gamecontroller are needed for the engine to boot.
    SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER);

    // No window, no GL context, no InitGraphics.
    // RenderSystem already created a NullBackend (UseNullBackend was called
    // before PreInit), so all GPU calls are no-ops.
    g_proxy->m_renderSys->SetPresentCallback([]() { /* headless, no swap */ });
    g_proxy->Init();

    int result = packer.Publish();
    packer.RestoreWorkingDirectory();

#ifdef _WIN32
    // Keep a failed publish's output readable in the console window the
    // editor spawned. POSIX has no `pause`, and the binary is run from a
    // terminal or a log capture there, so there is nothing to hold open.
    if (result != 0)
    {
      system("pause");
    }
#endif

    return result;
  }

} // namespace ToolKit

int main(int argc, char* argv[]) { return ToolKit::ToolKitMain(argc, argv); }
