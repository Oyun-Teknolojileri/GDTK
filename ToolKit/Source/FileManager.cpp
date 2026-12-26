/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "FileManager.h"

#include "Audio.h"
#include "EnvironmentComponent.h"
#include "Image.h"
#include "LightmapComponent.h"
#include "Logger.h"
#include "Material.h"
#include "Mesh.h"
#include "RenderSystem.h"
#include "Scene.h"
#include "Shader.h"
#include "Sky.h"
#include "Threads.h"
#include "ToolKit.h"

#include <mz.h>
#include <unzip.h>
#include <zip.h>

#include <algorithm>

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    /**
     * Containers held in memory while the pack encodes a window of files.
     *
     * The window is the memory bound: an encoded 2K container is megabytes, and the writer only
     * holds one window at a time.
     */
    constexpr size_t PackEncodeWindow = 32;

    /**
     * Adds the baked irradiance caches of an environment map to the paths, the ones that are on the disk.
     * @param hdri Knows how the cache files are named. Its image is not needed.
     * @param baseName Bake name, as in the IrradianceBakeFile of a sky.
     * @param paths Receives the diffuse cache and every specular level.
     * @return False when there is no diffuse cache, without it the runtime generates all of them.
     */
    bool CollectIrradianceCaches(const HdriPtr& hdri, const String& baseName, StringSet& paths)
    {
      String diffuse = TexturePath(hdri->ToDiffuseIrradianceFileName(baseName) + HDR);
      if (!CheckSystemFile(diffuse))
      {
        return false;
      }

      NormalizePathInplace(diffuse);
      paths.insert(diffuse);

      // Level 0 is the environment map itself, the bake starts from 1.
      const String specular = TexturePath(hdri->ToSpecularIrradianceFileName(baseName));
      for (int i = 1; i < (int) RHIConstants::SpecularIBLLods; i++)
      {
        String level = specular + std::to_string(i) + HDR;
        if (CheckSystemFile(level))
        {
          NormalizePathInplace(level);
          paths.insert(level);
        }
      }

      return true;
    }
  } // namespace

  FileManager::FileManager() {}

  FileManager::~FileManager()
  {
    if (m_zfile)
    {
      unzClose(m_zfile);
      m_zfile = nullptr;
    }
  }

  void FileManager::CloseZipFile()
  {
    if (m_zfile)
    {
      unzClose(m_zfile);
      m_zfile = nullptr;
    }

    // The table describes one pak. Once the handle is gone the table is stale, and a pack that
    // rewrote the pak while this process runs has to be able to read the new one back.
    m_zipFilesOffsetTable.clear();
    m_offsetTableCreated = false;
  }

  XmlFilePtr FileManager::GetXmlFile(const String& filePath)
  {
    String path            = filePath;
    ImageFileInfo fileInfo = {path, nullptr, nullptr, nullptr, 0};
    FileDataType data      = GetFile(FileType::Xml, fileInfo);
    return std::get<XmlFilePtr>(data);
  }

  uint8* FileManager::GetImageFile(const String& filePath, int* x, int* y, int* comp, int reqComp)
  {
    String path            = filePath;
    ImageFileInfo fileInfo = {path, x, y, comp, reqComp};
    FileDataType data      = GetFile(FileType::ImageUint8, fileInfo);
    return std::get<uint8*>(data);
  }

  float* FileManager::GetHdriFile(const String& filePath, int* x, int* y, int* comp, int reqComp)
  {
    String path            = filePath;
    ImageFileInfo fileInfo = {path, x, y, comp, reqComp};
    FileDataType data      = GetFile(FileType::ImageFloat, fileInfo);
    return std::get<float*>(data);
  }

  bool FileManager::ReadFileBuffer(const String& filePath, std::vector<ubyte>& out)
  {
    out.clear();

    String relativePath = filePath;
    GetRelativeResourcesPath(relativePath);

    if (!m_zfile && !m_ignorePakFile)
    {
      String pakPath = ConcatPaths({ResourceParentPath(), TKResourcePak});
      if (CheckSystemFile(pakPath))
      {
        m_zfile = unzOpen(pakPath.c_str());
      }
    }

    if (m_zfile && !m_ignorePakFile)
    {
      GenerateOffsetTableForPakFiles();

      uint bufferSize   = 0;
      ubyte* fileBuffer = ReadFileBufferFromZip(m_zfile, relativePath, bufferSize);
      if (fileBuffer == nullptr)
      {
        return false;
      }

      out.assign(fileBuffer, fileBuffer + bufferSize);
      SafeDelArray(fileBuffer);
      return true;
    }

    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file.is_open())
    {
      return false;
    }

    const std::streamoff size = file.tellg();
    if (size <= 0)
    {
      return false;
    }

    out.resize((size_t) size);
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(out.data()), size);
    return file.good();
  }

  FileManager::FileDataType FileManager::GetFile(FileType fileType, ImageFileInfo& fileInfo)
  {
    // Get relative path from Resources directory
    String relativePath = fileInfo.filePath;
    GetRelativeResourcesPath(relativePath);

    if (!m_zfile && !m_ignorePakFile)
    {
      String pakPath = ConcatPaths({ResourceParentPath(), TKResourcePak});
      if (CheckSystemFile(pakPath))
      {
        m_zfile = unzOpen(pakPath.c_str());
      }
    }

    if (m_zfile && !m_ignorePakFile)
    {
      GenerateOffsetTableForPakFiles();

      if (fileType == FileType::Xml)
      {
        return ReadXmlFileFromZip(m_zfile, relativePath, fileInfo.filePath.c_str());
      }
      else if (fileType == FileType::ImageUint8)
      {
        return ReadImageFileFromZip(m_zfile, relativePath, fileInfo);
      }
      else if (fileType == FileType::ImageFloat)
      {
        float* img = ReadHdriFileFromZip(m_zfile, relativePath, fileInfo);
        return img;
      }
      else if (fileType == FileType::Audio)
      {
        uint bufferSize   = 0;
        ubyte* fileBuffer = (ubyte*) ReadFileBufferFromZip(m_zfile, relativePath, bufferSize);
        if (bufferSize > 0)
        {
          if (AudioManager* audioMan = GetAudioManager())
          {
            return audioMan->DecodeFromMemory(fileBuffer, bufferSize);
          }
        }
      }
      else
      {
        assert(false && "Unimplemented file type.");
      }
    }
    else
    {
      // Zip pak not found, read from file at default path
      if (fileType == FileType::Xml)
      {
        return MakeNewPtr<XmlFile>(fileInfo.filePath.c_str());
      }
      else if (fileType == FileType::ImageUint8)
      {
        return ImageLoad(fileInfo.filePath.c_str(), fileInfo.x, fileInfo.y, fileInfo.comp, fileInfo.reqComp);
      }
      else if (fileType == FileType::ImageFloat)
      {
        float* img = ImageLoadF(fileInfo.filePath.c_str(), fileInfo.x, fileInfo.y, fileInfo.comp, fileInfo.reqComp);
        return img;
      }
      else if (fileType == FileType::Audio)
      {
        if (AudioManager* audioMan = GetAudioManager())
        {
          return audioMan->DecodeFromFile(fileInfo.filePath);
        }
      }
      else
      {
        assert(false && "Unimplemented file type.");
      }
    }

    // Suppress warning.
    return (uint8*) nullptr;
  }

  SoundBuffer FileManager::GetAudioFile(const String& filePath)
  {
    String path            = filePath;
    ImageFileInfo fileInfo = {path, nullptr, nullptr, nullptr, 0};
    FileDataType data      = GetFile(FileType::Audio, fileInfo);

    return std::get<SoundBuffer>(data);
  }

  int FileManager::PackResources()
  {
    String zipFile = ConcatPaths({ResourceParentPath(), TKResourcePak});

    // The pak is about to be replaced: drop the handle and the offset table that describes the old
    // one, or anything reading the resources later in this process keeps looking at a file that is
    // gone.
    CloseZipFile();

    if (CheckSystemFile(zipFile.c_str()))
    {
      if (m_zfile)
      {
        unzClose(m_zfile);
        m_zfile = nullptr;
      }

      std::error_code err;
      if (!std::filesystem::remove(zipFile, err))
      {
        TK_LOG("cannot remove %s! message: %s\n", TKResourcePak.c_str(), err.message().c_str());
        return -1;
      }
    }

    // Load all scenes once in order to fill resource managers
    TK_LOG("Packing Scenes\n");
    LoadAllScenes(ScenePath(""));

    TK_LOG("Packing Layers\n");
    LoadAllScenes(LayerPath(""));

    // Scenes only code opens - a prefab spawned by path - are referenced by no scene above, so the
    // project lists them in ExtraFiles.txt. Loading them here brings in what they use as well.
    TK_LOG("Packing extra scenes\n");
    LoadExtraScenes();

    // Get all paths of resources
    TK_LOG("Getting all used paths\n");
    GetAllUsedResourcePaths();

    // Which of those paths are data maps. The pack step has no material slot to look at, but the
    // materials it just loaded know what they use a texture for, and a normal map compressed as
    // colour is the one mistake this pipeline must not make on its own.
    CollectDataTexturePaths();

    // Zip used resources
    if (!ZipPack(zipFile))
    {
      // Error
      TK_ERR("Error zipping.");
      return -1;
    }
    else
    {
      TK_LOG("Resources packed.\n");
    }

    // Copy assets under android assets if exists
    String androidAssetFolder = ConcatPaths({ResourceParentPath(), "Android", "app", "src", "main", "assets"});
    String minResourcesPath   = ConcatPaths({ResourceParentPath(), TKResourcePak});
    if (CheckSystemFile(androidAssetFolder) && CheckSystemFile(minResourcesPath))
    {
      std::error_code ec;
      std::filesystem::copy(minResourcesPath,
                            androidAssetFolder,
                            std::filesystem::copy_options::overwrite_existing,
                            ec);
    }

    return 0;
  }

  bool FileManager::CheckFileFromResources(const String& path)
  {
    if (CheckSystemFile(path))
    {
      return true;
    }

    bool inPak = false;
    if (!m_ignorePakFile)
    {
      assert(!Main::GetInstance()->m_resourceRoot.empty() && "Resource root can't be empty.");

      String relativePath = path;
      UnixifyPath(relativePath);
      GetRelativeResourcesPath(relativePath);

      GenerateOffsetTableForPakFiles();
      inPak = IsFileInPak(relativePath);
    }

    return inPak;
  }

  void FileManager::LoadAllScenes(const String& path)
  {
    // Resources in the scene files
    for (const auto& entry : std::filesystem::directory_iterator(path))
    {
      if (entry.is_directory())
      {
        // Go scenes in directories
        LoadAllScenes(PathToString(entry.path()));
        continue;
      }

      // Load all scenes
      String pt = PathToString(entry.path());
      String name, ext;
      DecomposePath(pt, nullptr, &name, &ext);

      if (ext == SCENE || ext == LAYER)
      {
        LoadSceneForPack(pt);
      }
    }
  }

  void FileManager::LoadSceneForPack(const String& path)
  {
    String name;
    DecomposePath(path, nullptr, &name, nullptr);
    TK_LOG("Packing Scene: %s\n", name.c_str());

    ScenePtr scene = GetSceneManager()->Create<Scene>(path);
    scene->Load();
    scene->Init();

    GetRenderSystem()->FlushRenderTasks(); // Finalize loading baked files.
  }

  void FileManager::LoadExtraScenes()
  {
    for (const String& path : ReadExtraFileList())
    {
      String ext;
      DecomposePath(path, nullptr, nullptr, &ext);
      if (ext != SCENE && ext != LAYER)
      {
        continue;
      }

      if (!CheckSystemFile(path))
      {
        TK_WRN("ExtraFiles.txt lists a scene that does not exist: %s", path.c_str());
        continue;
      }

      LoadSceneForPack(path);
    }
  }

  void FileManager::GetAllUsedResourcePaths()
  {
    std::unordered_map<String, ResourcePtr> mp;

    // Get all engine resources
    GetAllPaths(DefaultPath());

    // Material
    mp = GetMaterialManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;

      // Skip default.material
      if (!it->second->m_loaded)
      {
        continue;
      }

      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Materials");
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Meshes
    mp = GetMeshManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;
      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Meshes");
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Animations
    mp = GetAnimationManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;
      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Meshes");
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Skeletons
    mp = GetSkeletonManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;
      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Meshes");
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Prefabs
    mp = GetSceneManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;
      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Prefabs");
        if (index == String::npos)
        {
          continue;
        }
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Shaders
    mp = GetShaderManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;
      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Shaders");
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Textures
    mp = GetTextureManager()->m_storage;
    for (auto it = mp.begin(); it != mp.end(); it++)
    {
      String absolutePath = it->first;
      // If the path is relative, make it absolute
      if (absolutePath[0] == '.')
      {
        size_t index = absolutePath.find("Textures");
        absolutePath = absolutePath.substr(index);
        absolutePath = ConcatPaths({DefaultPath(), absolutePath});
      }

      m_allPaths.insert(absolutePath);
    }

    // Scenes
    GetAllPaths(ScenePath(""));

    // Layers
    GetAllPaths(LayerPath(""));

    // Fonts. A Text entity names its font in a string parameter and no resource manager tracks the file, so the
    // project's font folder is packed whole. The engine fonts are already in through DefaultPath above.
    std::error_code fontDirErr;
    const String projectFonts = FontPath("");
    if (std::filesystem::is_directory(projectFonts, fontDirErr))
    {
      GetAllPaths(projectFonts);
    }

    // Light probe bakes. A .pbs is not a Resource: a component names it in a string parameter and
    // ProbeBrickPool.cpp loads it, so none of the managers above reports it. Without this walk a
    // published build keeps its scenes and silently loses its global illumination, because the
    // file they reference never enters the pak.
    for (auto& sceneEntry : GetSceneManager()->m_storage)
    {
      Scene* scene = sceneEntry.second != nullptr ? sceneEntry.second->As<Scene>() : nullptr;
      if (scene == nullptr)
      {
        continue;
      }

      for (const EntityPtr& ntt : scene->GetEntities())
      {
        // Lightmaps: same story, a .lmp named by the entities' LightmapComponent.
        if (LightmapComponentPtr lightmap = ntt->GetComponent<LightmapComponent>())
        {
          if (!lightmap->GetBakeFileVal().empty())
          {
            String lightmapPath = lightmap->GetBakeFileVal();
            if (!std::filesystem::path(lightmapPath).is_absolute())
            {
              lightmapPath = ConcatPaths({ResourcePath(), lightmapPath});
            }

            NormalizePathInplace(lightmapPath);
            m_allPaths.insert(lightmapPath);
          }
        }

        // Irradiance caches of the skies and the environment volumes. They are only read when the environment is
        // drawn, which never happens here, so the texture manager does not know them either. A build without
        // them still runs, but it convolves the environment on the device at every start, seconds on a phone.
        // The engine's own caches came with DefaultPath above.
        if (SkyBase* sky = ntt->As<SkyBase>())
        {
          const String bakeName = sky->GetIrradianceBakeFileVal();
          if (!bakeName.empty() && !HasToolKitRoot(bakeName) &&
              !CollectIrradianceCaches(MakeNewPtr<Hdri>(), bakeName, m_allPaths))
          {
            TK_WRN("Sky '%s' names an irradiance bake that does not exist: %s",
                   sky->GetNameVal().c_str(),
                   bakeName.c_str());
          }
        }

        if (EnvironmentComponentPtr environment = ntt->GetComponent<EnvironmentComponent>())
        {
          // A volume finds its caches by the name of its image.
          HdriPtr hdri = environment->GetHdriVal();
          if (hdri != nullptr && !hdri->IsDynamic())
          {
            const String bakeName = hdri->GenerateBakedEnvironmentFileBaseName();
            if (!HasToolKitRoot(bakeName))
            {
              CollectIrradianceCaches(hdri, bakeName, m_allPaths);
            }
          }
        }

        LightProbeVolumeComponentPtr probe = ntt->GetComponent<LightProbeVolumeComponent>();
        if (probe == nullptr || probe->GetBakeFileVal().empty())
        {
          continue;
        }

        String probePath = probe->GetBakeFileVal();
        if (!std::filesystem::path(probePath).is_absolute())
        {
          probePath = ConcatPaths({ResourcePath(), probePath});
        }

        NormalizePathInplace(probePath);
        m_allPaths.insert(probePath);
      }
    }

    // Extra files that the use provided
    GetExtraFilePaths();
  }

  bool FileManager::CheckPakFile() { return m_zfile != nullptr; }

  bool FileManager::ZipPack(const String& zipName)
  {
    zipFile zFile = zipOpen64(zipName.c_str(), 0);

    if (zFile == NULL)
    {
      printf("Error opening zip.\n");
      zipClose(zFile, NULL);
      return false;
    }

    // The pack loop cost is dominated by texture encoding, which is seconds per image and used to
    // run inline: a project that still ships plain images spent all of its time with one core busy.
    // Paths are taken in windows, the window is encoded on a pool, and the window is then written in
    // order - the writer is the only thread that touches the zip, and memory stays bounded because a
    // window holds at most PackEncodeWindow containers.
    std::vector<String> paths(m_allPaths.begin(), m_allPaths.end());
    std::vector<std::vector<ubyte>> encodedWindow(PackEncodeWindow);

    for (size_t begin = 0; begin < paths.size(); begin += PackEncodeWindow)
    {
      const size_t end = std::min(begin + PackEncodeWindow, paths.size());

      for (std::vector<ubyte>& slot : encodedWindow)
      {
        slot.clear();
      }

      // The engine's bulk pool decides the width; the loop itself only walks the window.
      std::for_each(TKExecBy(WorkerManager::BulkPool),
                    paths.begin() + (std::ptrdiff_t) begin,
                    paths.begin() + (std::ptrdiff_t) end,
                    [this, begin, &paths, &encodedWindow](const String& path)
                    {
                      const size_t index = (size_t) (&path - paths.data());
                      if (ShouldCompressForPack(path))
                      {
                        EncodeForPack(path, encodedWindow[index - begin]);
                      }
                    });

      for (size_t index = begin; index < end; ++index)
      {
        // Only hand the window result over when this file was a compression candidate; nullptr means
        // "decide for yourself", and an empty vector means "tried and failed", which must not be
        // retried with a second multi second encode.
        const std::vector<ubyte>* encoded =
            ShouldCompressForPack(paths[index]) ? &encodedWindow[index - begin] : nullptr;

        if (!AddFileToZip(zFile, paths[index].c_str(), encoded))
        {
          TK_WRN("Failed to add this file to zip: %s\n", paths[index].c_str());
        }
      }
    }

    zipClose(zFile, NULL);

    return true;
  }

  bool FileManager::EncodeForPack(const String& filename, std::vector<ubyte>& encoded)
  {
    encoded.clear();

    if (!ShouldCompressForPack(filename.c_str()))
    {
      return false;
    }

    // A data map takes the UASTC/linear settings: the pack step has no slot to read, but the
    // materials it just loaded said which files are used as normal and metallic-roughness maps.
    TextureCompressionOptions options = m_packCompression;
    if (m_packDataTextures.count(ToLower(NormalizePath(filename))) > 0)
    {
      options.Format    = TextureCompressionOptions::Codec::UASTC;
      options.Srgb      = false;
      options.NormalMap = false;
    }

    return CompressFileToMemory(filename, options, encoded) && !encoded.empty();
  }

  bool FileManager::AddFileToZip(ZipFile zfile, const char* filename, const std::vector<ubyte>* preEncoded)
  {
    if (zfile == NULL || filename == NULL)
    {
      return false;
    }

    String filenameStr = String(filename);
    size_t index       = filenameStr.find("Resources");
    if (index == String::npos)
    {
      TK_ERR("Resource is not under resources path: %s", filename);
      return false;
    }

    constexpr int length = sizeof("Resources");
    filenameStr          = filenameStr.substr(index + length);

    // A texture that never went through Import still ships compressed: the encoded bytes replace the
    // file's own bytes under the same entry name, which is what keeps every material reference in the
    // pak valid (the runtime sniffs the container, not the extension).
    std::vector<ubyte> owned;
    const std::vector<ubyte>* encoded = preEncoded;

    if (encoded == nullptr && ShouldCompressForPack(filename))
    {
      EncodeForPack(filename, owned);
      encoded = &owned;
    }

    std::vector<ubyte> raw;
    const char* data     = nullptr;
    size_t dataLength    = 0;
    uint64 originalBytes = 0;

    if (encoded != nullptr && !encoded->empty())
    {
      data          = reinterpret_cast<const char*>(encoded->data());
      dataLength    = encoded->size();
      originalBytes = GetFileSize(filename);

      m_packStats.Encoded++;
      m_packStats.InputBytes  += originalBytes;
      m_packStats.OutputBytes += dataLength;

      TK_LOG("Packed compressed: %s (%llu -> %zu bytes)", filenameStr.c_str(), originalBytes, dataLength);
    }
    else if (encoded != nullptr)
    {
      m_packStats.Failed++;
      TK_WRN("Could not compress %s, packing the file as it is.", filename);
    }

    if (data == nullptr)
    {
      std::basic_ifstream<char> stream(filename, std::ios::binary);
      if (!stream)
      {
        return false;
      }
      stream.unsetf(std::ios::skipws);
      stream.seekg(0, std::ios::end); // Determine stream size
      const size_t flen = (size_t) stream.tellg();

      stream.seekg(0, std::ios::beg);
      raw.resize(flen);
      stream.read(reinterpret_cast<char*>(raw.data()), (std::streamsize) flen);
      if (!stream.good() && !stream.eof())
      {
        return false;
      }

      data       = reinterpret_cast<const char*>(raw.data());
      dataLength = raw.size();
    }

    // Compression level is -1 which is default, use 0 for no compression, 1 for best speed.
    const int ret =
        zipOpenNewFileInZip64(zfile, filenameStr.c_str(), NULL, NULL, 0, NULL, 0, NULL, MZ_COMPRESS_METHOD_ZSTD, -1, 0);

    if (ret != ZIP_OK)
    {
      zipCloseFileInZip(zfile);
      return false;
    }

    if (zipWriteInFileInZip(zfile, data, static_cast<uint>(dataLength)) != ZIP_OK)
    {
      zipCloseFileInZip(zfile);
      return false;
    }

    zipCloseFileInZip(zfile);

    return true;
  }

  void FileManager::SetPackCompressionOptions(const TextureCompressionOptions& options)
  {
    m_packCompression        = options;
    m_compressTexturesInPack = true;
  }

  void FileManager::DisablePackCompression() { m_compressTexturesInPack = false; }

  bool FileManager::ShouldCompressForPack(const String& filename)
  {
    if (!m_compressTexturesInPack)
    {
      return false;
    }

    String ext;
    DecomposePath(filename, nullptr, nullptr, &ext);
    ext = ToLower(ext);

    // HDRI stays float, KTX2 is already a container, and the rest of the engine's own resources
    // (icons, splash) are tiny, so they are packed untouched.
    if (ext == KTX2 || ext == HDR || !SupportedImageFormat(ext))
    {
      return false;
    }

    // Only the project's own resources. DefaultPath() is the engine's shared resource folder, which
    // every project ships as it is.
    const String resourceRoot = NormalizePath(ResourcePath());
    const String filePath     = NormalizePath(filename);
    return filePath.rfind(resourceRoot, 0) == 0;
  }

  void FileManager::CollectDataTexturePaths()
  {
    m_packDataTextures.clear();

    auto add = [this](const TexturePtr& texture)
    {
      if (texture == nullptr)
      {
        return;
      }

      String path = texture->GetFile();
      NormalizePathInplace(path);
      UnixifyPath(path);
      m_packDataTextures.insert(ToLower(path));
    };

    size_t materialCount = 0;
    for (const auto& entry : GetMaterialManager()->m_storage)
    {
      MaterialPtr material = std::dynamic_pointer_cast<Material>(entry.second);
      if (material == nullptr)
      {
        continue;
      }

      materialCount++;

      // Normal and metallic-roughness maps hold numbers, not colour. Colour maps need no list:
      // they are what the default options already describe.
      add(material->GetNormalTextureVal());
      add(material->GetMetallicRoughnessTextureVal());
    }

    TK_LOG("Packing: %zu data texture path(s) known from %zu material(s).", m_packDataTextures.size(), materialCount);
  }

  uint64 FileManager::GetFileSize(const String& filename)
  {
    std::error_code err;
    const std::uintmax_t size = std::filesystem::file_size(filename, err);
    return err ? 0 : (uint64) size;
  }

  FileManager::PackCompressionStats FileManager::GetPackCompressionStats() const { return m_packStats; }

  void FileManager::GetAllPaths(const String& path)
  {
    for (const auto& entry : std::filesystem::directory_iterator(path))
    {
      if (entry.is_directory())
      {
        // Go animations in directories
        GetAllPaths(PathToString(entry.path()));
        continue;
      }

      m_allPaths.insert(PathToString(std::filesystem::absolute(entry.path())));
    }
  }

  void FileManager::GetExtraFilePaths()
  {
    for (const String& path : ReadExtraFileList())
    {
      m_allPaths.insert(path);
    }
  }

  StringArray FileManager::ReadExtraFileList()
  {
    StringArray paths;

    String extraFilesPath = ConcatPaths({ResourcePath(), "ExtraFiles.txt"});
    if (!CheckSystemFile(extraFilesPath))
    {
      TK_WRN("'ExtraFiles.txt' is not found in resources path.");
      return paths;
    }

    String line;
    std::fstream file(extraFilesPath);
    while (std::getline(file, line))
    {
      line = Trim(line);
      if (line.empty() || line[0] == '#') // Blank or comment.
      {
        continue;
      }

      paths.push_back(ConcatPaths({ResourcePath(), line}));
    }

    return paths;
  }

  String FileManager::ReadAllText(const String& file)
  {
    std::ifstream inputFile(file, std::ios::binary); // Replace with your file path

    if (!inputFile.is_open())
    {
      TK_ERR("cannot read all text! file: %s", file.c_str());
      assert(0);
      return "";
    }

    inputFile.seekg(0, std::ios::end);
    std::streampos fileSize = inputFile.tellg();
    inputFile.seekg(0, std::ios::beg);

    // Create a string of size, filled with spaces
    std::string fileContent(fileSize, ' ');
    inputFile.read(&fileContent[0], fileSize);
    return fileContent;
  }

  void FileManager::WriteAllText(const String& file, const String& text)
  {
    std::ofstream outputFile(file);

    if (!outputFile.is_open())
    {
      TK_ERR("cannot write all text! file: %s", file.c_str());
      assert(0);
      return;
    }

    outputFile << text; // Write the text to the file
    outputFile.close();
  }

  void FileManager::CreateResourceFolder(const String& folder)
  {
    String root = ResourcePath();
    if (!StartsWith(folder, root))
    {
      TK_ERR("Folder must be under resource path.");
      return;
    }

    std::error_code err;
    std::filesystem::create_directories(folder, err);
    if (err)
    {
      TK_ERR("Failed to create directory: %s", err.message().c_str());
    }
  }

  void FileManager::GetRelativeResourcesPath(String& path)
  {
    size_t index = path.find("Resources");
    if (index != String::npos)
    {
      constexpr int length = sizeof("Resources");
      path                 = path.substr(index + length);
    }
  }

  XmlFilePtr FileManager::ReadXmlFileFromZip(ZipFile zfile, const String& relativePath, const char* path)
  {
    // Check offset map of file
    String unixifiedPath = relativePath;
    UnixifyPath(unixifiedPath);
    ZPOS64_T offset = m_zipFilesOffsetTable[unixifiedPath].first;
    if (offset != 0)
    {
      if (unzSetOffset64(zfile, offset) == UNZ_OK)
      {
        if (unzOpenCurrentFile(zfile) == UNZ_OK)
        {
          unz_file_info fileInfo;
          memset(&fileInfo, 0, sizeof(unz_file_info));

          if (unzGetCurrentFileInfo(zfile, &fileInfo, NULL, 0, NULL, 0, NULL, 0) == UNZ_OK)
          {
            XmlFilePtr file = CreateXmlFileFromZip(zfile, relativePath, static_cast<uint>(fileInfo.uncompressed_size));
            return file;
          }
        }
      }
    }

    // If the file is not found return the file from path
    return MakeNewPtr<XmlFile>(path);
  }

  uint8* FileManager::ReadImageFileFromZip(ZipFile zfile, const String& relativePath, ImageFileInfo& fileInfo)
  {
    // Check offset map of file
    String unixifiedPath = relativePath;
    UnixifyPath(unixifiedPath);
    ZPOS64_T offset = m_zipFilesOffsetTable[unixifiedPath].first;
    if (offset != 0)
    {
      if (unzSetOffset64(zfile, offset) == UNZ_OK)
      {
        if (unzOpenCurrentFile(zfile) == UNZ_OK)
        {
          unz_file_info unzFileInfo;
          memset(&unzFileInfo, 0, sizeof(unz_file_info));

          if (unzGetCurrentFileInfo(zfile, &unzFileInfo, NULL, 0, NULL, 0, NULL, 0) == UNZ_OK)
          {
            fileInfo.filePath = relativePath;
            uint8* img = CreateImageFileFromZip(zfile, static_cast<uint>(unzFileInfo.uncompressed_size), fileInfo);
            return img;
          }
        }
      }
    }

    // If the file is not found return the file from path
    return ImageLoad(fileInfo.filePath.c_str(), fileInfo.x, fileInfo.y, fileInfo.comp, fileInfo.reqComp);
  }

  float* FileManager::ReadHdriFileFromZip(ZipFile zfile, const String& relativePath, ImageFileInfo& fileInfo)
  {
    // Check offset map of file
    String unixifiedPath = relativePath;
    UnixifyPath(unixifiedPath);
    ZPOS64_T offset = m_zipFilesOffsetTable[unixifiedPath].first;
    if (offset != 0)
    {
      if (unzSetOffset64(zfile, offset) == UNZ_OK)
      {
        if (unzOpenCurrentFile(zfile) == UNZ_OK)
        {
          unz_file_info unzFileInfo;
          memset(&unzFileInfo, 0, sizeof(unz_file_info));

          if (unzGetCurrentFileInfo(zfile, &unzFileInfo, NULL, 0, NULL, 0, NULL, 0) == UNZ_OK)
          {
            fileInfo.filePath = relativePath;
            float* img = CreateHdriFileFromZip(zfile, static_cast<uint>(unzFileInfo.uncompressed_size), fileInfo);
            return img;
          }
        }
      }
    }

    // If the file is not found return the file from path
    return ImageLoadF(fileInfo.filePath.c_str(), fileInfo.x, fileInfo.y, fileInfo.comp, fileInfo.reqComp);
  }

  ubyte* FileManager::ReadFileBufferFromZip(ZipFile zfile, const String& relativePath, uint& bufferSize)
  {
    // Check offset map of file
    String unixifiedPath = relativePath;
    UnixifyPath(unixifiedPath);
    ZPOS64_T offset = m_zipFilesOffsetTable[unixifiedPath].first;

    if (offset != 0)
    {
      if (unzSetOffset64(zfile, offset) == UNZ_OK)
      {
        if (unzOpenCurrentFile(zfile) == UNZ_OK)
        {
          unz_file_info unzFileInfo;
          memset(&unzFileInfo, 0, sizeof(unz_file_info));

          if (unzGetCurrentFileInfo(zfile, &unzFileInfo, NULL, 0, NULL, 0, NULL, 0) == UNZ_OK)
          {
            // Read file
            bufferSize        = (uint) unzFileInfo.uncompressed_size;
            ubyte* fileBuffer = new ubyte[bufferSize]();
            uint readBytes    = unzReadCurrentFile(zfile, fileBuffer, bufferSize);

            if (readBytes < 0)
            {
              GetLogger()->Log("Error reading compressed file: " + relativePath);
              SafeDelArray(fileBuffer);

              return nullptr;
            }
            else
            {
              return fileBuffer;
            }
          }
        }
      }
    }

    return nullptr;
  }

  XmlFilePtr FileManager::CreateXmlFileFromZip(ZipFile zfile, const String& filename, uint filesize)
  {
    // Read file
    char* fileBuffer = new char[filesize]();
    uint readBytes   = unzReadCurrentFile(zfile, fileBuffer, filesize);
    if (readBytes < 0)
    {
      GetLogger()->Log("Error reading compressed file: " + filename);
      TK_ERR("Error reading compressed file: %s", filename.c_str());
    }

    // Create XmlFile object
    XmlFilePtr file = MakeNewPtr<XmlFile>(fileBuffer, readBytes);

    SafeDelArray(fileBuffer);

    return file;
  }

  uint8* FileManager::CreateImageFileFromZip(ZipFile zfile, uint filesize, ImageFileInfo& fileInfo)
  {
    ubyte* fileBuffer = new ubyte[filesize]();
    uint readBytes    = unzReadCurrentFile(zfile, fileBuffer, filesize);
    if (readBytes < 0)
    {
      GetLogger()->Log("Error reading compressed file: " + fileInfo.filePath);
      TK_ERR("Error reading compressed file: %s", fileInfo.filePath.c_str());
    }

    // Load image
    uint8* img = ImageLoadFromMemory(fileBuffer, filesize, fileInfo.x, fileInfo.y, fileInfo.comp, fileInfo.reqComp);

    SafeDelArray(fileBuffer);

    return img;
  }

  float* FileManager::CreateHdriFileFromZip(ZipFile zfile, uint filesize, ImageFileInfo& fileInfo)
  {
    ubyte* fileBuffer = new ubyte[filesize]();
    uint readBytes    = unzReadCurrentFile(zfile, fileBuffer, filesize);
    if (readBytes < 0)
    {
      GetLogger()->Log("Error reading compressed file: " + fileInfo.filePath);
      TK_ERR("Error reading compressed file: %s", fileInfo.filePath.c_str());
    }

    // Load image
    float* img = ImageLoadFromMemoryF(fileBuffer, filesize, fileInfo.x, fileInfo.y, fileInfo.comp, fileInfo.reqComp);

    SafeDelArray(fileBuffer);

    return img;
  }

  void FileManager::GenerateOffsetTableForPakFiles()
  {
    if (m_offsetTableCreated)
    {
      return;
    }

    String pakPath = ConcatPaths({ResourceParentPath(), TKResourcePak});

    if (!m_zfile)
    {
      m_zfile = unzOpen(pakPath.c_str());
    }

    // No pak (yet). Caching an empty table here is what used to make every later read fail: a lookup
    // during packing runs before the pak exists, and after the pack the table was already marked
    // complete with nothing in it.
    if (m_zfile == nullptr)
    {
      return;
    }

    if (unzGoToFirstFile(m_zfile) == UNZ_OK)
    {
      do
      {
        if (unzOpenCurrentFile(m_zfile) == UNZ_OK)
        {
          unz_file_info fileInfo;
          memset(&fileInfo, 0, sizeof(unz_file_info));

          if (unzGetCurrentFileInfo(m_zfile, &fileInfo, NULL, 0, NULL, 0, NULL, 0) == UNZ_OK)
          {
            // Get file name
            char* filename = new char[fileInfo.size_filename + 1]();
            unzGetCurrentFileInfo(m_zfile, &fileInfo, filename, fileInfo.size_filename + 1, NULL, 0, NULL, 0);
            filename[fileInfo.size_filename] = '\0';

            std::pair<ZPOS64_T, uint> element;
            element.first  = unzGetOffset64(m_zfile);
            element.second = (uint) fileInfo.uncompressed_size;

            // Unixfy the path
            String filenameStr(filename);
            UnixifyPath(filenameStr);

            m_zipFilesOffsetTable[filenameStr.c_str()] = element;

            SafeDelArray(filename);
          }
        }
      } while (unzGoToNextFile(m_zfile) == UNZ_OK);
    }

    m_offsetTableCreated = true;
  }

  bool FileManager::IsFileInPak(const String& filename)
  {
    if (m_zipFilesOffsetTable.find(filename.c_str()) == m_zipFilesOffsetTable.end())
    {
      return false;
    }

    return true;
  }
} // namespace ToolKit
